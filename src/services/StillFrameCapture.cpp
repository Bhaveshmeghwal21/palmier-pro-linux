// SPDX-License-Identifier: GPL-3.0-or-later
//
// services/StillFrameCapture.cpp — see StillFrameCapture.hpp for the contract.

#include "services/StillFrameCapture.hpp"

namespace palmier::services {
namespace {

Result<gpu::RenderedFrame> renderFrame(gpu::Compositor& compositor, const Project& project,
                                       Duration position) {
    return compositor.renderAt(
        project, position,
        gpu::RenderTarget::forCanvas(project.canvas, gpu::RgbaColor::opaqueBlack()));
}

}  // namespace

Result<void> captureFrame(gpu::Compositor& compositor, const Project& project, Duration position,
                          const std::filesystem::path& path, const ImageEncoder& encoder) {
    Result<gpu::RenderedFrame> rendered = renderFrame(compositor, project, position);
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

    Result<gpu::RenderedFrame> rendered = renderFrame(compositor, project, position);
    if (rendered.isError()) {
        return err<EncodedFramePreview>(std::move(rendered).error());
    }

    const gpu::RenderedFrame& frame = rendered.value();
    auto preview =
        encoder(static_cast<const std::uint8_t*>(frame.hostData()), frame.width(), frame.height());
    if (preview.isError()) return preview;

    const EncodedFramePreview& image = preview.value();
    if (image.pngBase64.empty() || image.pngBase64.size() > kFramePreviewMaxBase64Bytes ||
        image.width == 0 || image.width > kFramePreviewMaxEdge || image.height == 0 ||
        image.height > kFramePreviewMaxEdge) {
        return err<EncodedFramePreview>(makeError(ErrorCode::Io, "invalid frame preview size"));
    }
    return preview;
}

}  // namespace palmier::services
