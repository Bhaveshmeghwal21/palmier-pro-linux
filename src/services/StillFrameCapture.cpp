// SPDX-License-Identifier: GPL-3.0-or-later
//
// services/StillFrameCapture.cpp — see StillFrameCapture.hpp for the contract.

#include "services/StillFrameCapture.hpp"

#include <algorithm>
#include <cmath>

namespace palmier::services {

Result<gpu::RenderedFrame> renderTimelineFrame(gpu::Compositor& compositor, const Project& project,
                                               Duration position) {
    return compositor.renderAt(
        project, position,
        gpu::RenderTarget::forCanvas(project.canvas, gpu::RgbaColor::opaqueBlack()));
}

namespace {

Result<EncodedFramePreview> encodePreview(const std::uint8_t* pixels, std::uint32_t width,
                                          std::uint32_t height,
                                          const FramePreviewEncoder& encoder) {
    auto preview = encoder(pixels, width, height);
    if (preview.isError()) return preview;

    const EncodedFramePreview& image = preview.value();
    if (image.pngBase64.empty() || image.pngBase64.size() > kFramePreviewMaxBase64Bytes ||
        image.width == 0 || image.width > kFramePreviewMaxEdge || image.height == 0 ||
        image.height > kFramePreviewMaxEdge) {
        return err<EncodedFramePreview>(makeError(ErrorCode::Io, "invalid frame preview size"));
    }
    return preview;
}

void placeTile(const gpu::RenderedFrame& frame, std::vector<std::uint8_t>& sheet,
               std::uint32_t sheetWidth, const ContactSheetTile& tile) {
    const auto* pixels = static_cast<const std::uint8_t*>(frame.hostData());
    // Sample at the center of each destination pixel. The source is the full canvas,
    // so titles, effects and transforms are evaluated at the same resolution as playback.
    for (std::uint32_t y = 0; y < tile.height; ++y) {
        const auto sourceY =
            (static_cast<std::uint64_t>(2 * y + 1) * frame.height()) / (2 * tile.height);
        for (std::uint32_t x = 0; x < tile.width; ++x) {
            const auto sourceX =
                (static_cast<std::uint64_t>(2 * x + 1) * frame.width()) / (2 * tile.width);
            const auto sourceOffset = (sourceY * frame.width() + sourceX) * 4;
            const auto targetOffset = ((tile.y + y) * sheetWidth + tile.x + x) * 4;
            std::copy_n(pixels + sourceOffset, 4, sheet.data() + targetOffset);
        }
    }
}

void scaleTileBounds(ContactSheetTile& tile, Resolution sheet, const EncodedFramePreview& image) {
    const std::uint32_t right = (tile.x + tile.width) * image.width / sheet.width;
    const std::uint32_t bottom = (tile.y + tile.height) * image.height / sheet.height;
    tile.x = tile.x * image.width / sheet.width;
    tile.y = tile.y * image.height / sheet.height;
    tile.width = std::max(1u, right - tile.x);
    tile.height = std::max(1u, bottom - tile.y);
}

}  // namespace

Result<void> captureFrame(gpu::Compositor& compositor, const Project& project, Duration position,
                          const std::filesystem::path& path, const ImageEncoder& encoder) {
    Result<gpu::RenderedFrame> rendered = renderTimelineFrame(compositor, project, position);
    if (rendered.isError()) {
        return err(std::move(rendered).error());
    }

    const gpu::RenderedFrame& frame = rendered.value();
    const auto* pixels = static_cast<const std::uint8_t*>(frame.hostData());
    return encoder(pixels, frame.width(), frame.height(), path);
}

Result<EncodedFramePreview> captureFramePreview(gpu::Compositor& compositor, const Project& project,
                                                Duration position,
                                                const FramePreviewEncoder& encoder) {
    if (!encoder) {
        return err<EncodedFramePreview>(unsupported("no frame preview encoder is configured"));
    }

    Result<gpu::RenderedFrame> rendered = renderTimelineFrame(compositor, project, position);
    if (rendered.isError()) {
        return err<EncodedFramePreview>(std::move(rendered).error());
    }

    const gpu::RenderedFrame& frame = rendered.value();
    return encodePreview(static_cast<const std::uint8_t*>(frame.hostData()), frame.width(),
                         frame.height(), encoder);
}

Result<EncodedContactSheet> captureFrameContactSheet(gpu::Compositor& compositor,
                                                     const Project& project,
                                                     std::span<const Duration> positions,
                                                     const FramePreviewEncoder& encoder) {
    if (positions.size() < kContactSheetMinFrames || positions.size() > kContactSheetMaxFrames) {
        return err<EncodedContactSheet>(invalidArgument("contact sheet requires 2 to 6 positions"));
    }
    if (std::any_of(positions.begin(), positions.end(),
                    [](Duration position) { return position < Duration::zero(); })) {
        return err<EncodedContactSheet>(invalidArgument("contact sheet positions must be >= 0"));
    }
    if (!project.canvas.isValid()) {
        return err<EncodedContactSheet>(invalidArgument("contact sheet requires a valid canvas"));
    }
    if (!encoder) {
        return err<EncodedContactSheet>(unsupported("no frame preview encoder is configured"));
    }

    constexpr std::uint32_t columns = 2;
    constexpr std::uint32_t gap = 8;
    const auto rows = static_cast<std::uint32_t>((positions.size() + columns - 1) / columns);
    const std::uint32_t availableWidth = kFramePreviewMaxEdge - (columns - 1) * gap;
    const std::uint32_t availableHeight = kFramePreviewMaxEdge - (rows - 1) * gap;
    const double scale =
        std::min({1.0, static_cast<double>(availableWidth / columns) / project.canvas.width,
                  static_cast<double>(availableHeight / rows) / project.canvas.height});
    const auto tileWidth =
        std::max(1u, static_cast<std::uint32_t>(std::round(project.canvas.width * scale)));
    const auto tileHeight =
        std::max(1u, static_cast<std::uint32_t>(std::round(project.canvas.height * scale)));
    const Resolution sheet{columns * tileWidth + (columns - 1) * gap,
                           rows * tileHeight + (rows - 1) * gap};

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(sheet.width) * sheet.height * 4, 24);
    for (std::size_t alpha = 3; alpha < pixels.size(); alpha += 4) pixels[alpha] = 255;
    std::vector<ContactSheetTile> tiles;
    tiles.reserve(positions.size());
    for (auto i = 0u; i < positions.size(); ++i) {
        const ContactSheetTile tile{positions[i], (i % columns) * (tileWidth + gap),
                                    (i / columns) * (tileHeight + gap), tileWidth, tileHeight};
        auto rendered = renderTimelineFrame(compositor, project, tile.position);
        if (rendered.isError()) return err<EncodedContactSheet>(std::move(rendered).error());
        placeTile(rendered.value(), pixels, sheet.width, tile);
        tiles.push_back(tile);
    }

    auto encoded = encodePreview(pixels.data(), sheet.width, sheet.height, encoder);
    if (encoded.isError()) return err<EncodedContactSheet>(std::move(encoded).error());
    auto image = std::move(encoded).value();
    for (ContactSheetTile& tile : tiles) scaleTileBounds(tile, sheet, image);
    return EncodedContactSheet{std::move(image), std::move(tiles)};
}

}  // namespace palmier::services
