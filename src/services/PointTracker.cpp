// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/PointTracker.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "services/StillFrameCapture.hpp"

namespace palmier::services {
namespace {

constexpr double kMinCorrelation = 0.70;
constexpr double kMinPeakGap = 0.06;
constexpr double kFullConfidencePeakGap = 0.15;
constexpr double kMinVariance = 16.0;  // Luma standard deviation of four 8-bit levels.

// Inclusive canvas bounds. Only the search region and its patch margins need luma conversion.
struct Bounds {
    std::int64_t left;
    std::int64_t top;
    std::int64_t right;
    std::int64_t bottom;
};

struct LumaRegion {
    int width;
    int height;
    std::vector<std::uint8_t> pixels;
};

LumaRegion readLuma(const gpu::RenderedFrame& frame, Bounds bounds) {
    LumaRegion region{static_cast<int>(bounds.right - bounds.left + 1),
                      static_cast<int>(bounds.bottom - bounds.top + 1),
                      {}};
    region.pixels.reserve(static_cast<std::size_t>(region.width) * region.height);
    const auto* rgba = static_cast<const std::uint8_t*>(frame.hostData());
    for (auto y = bounds.top; y <= bounds.bottom; ++y) {
        for (auto x = bounds.left; x <= bounds.right; ++x) {
            const auto* pixel = rgba + (static_cast<std::size_t>(y) * frame.width() + x) * 4;
            region.pixels.push_back(
                static_cast<std::uint8_t>((54 * pixel[0] + 183 * pixel[1] + 19 * pixel[2]) / 256));
        }
    }
    return region;
}

struct Statistics {
    int sum = 0;
    int squares = 0;

    void add(int pixel) {
        sum += pixel;
        squares += pixel * pixel;
    }

    // Scaled zero-mean energy. A 21×21 patch's sums fit in int, but their products need 64 bits.
    [[nodiscard]] double energy(int count) const {
        return static_cast<double>(count) * squares - static_cast<double>(sum) * sum;
    }
};

struct ReferencePatch {
    std::vector<std::uint8_t> luma;
    Statistics stats;
    int edge;
};

double correlation(const ReferencePatch& reference, const LumaRegion& region, int x, int y) {
    Statistics candidate;
    int dot = 0;
    for (int row = 0; row < reference.edge; ++row) {
        const auto* pixels = region.pixels.data() + (y + row) * region.width + x;
        const auto* expected = reference.luma.data() + row * reference.edge;
        for (int column = 0; column < reference.edge; ++column) {
            const int pixel = pixels[column];
            candidate.add(pixel);
            dot += pixel * expected[column];
        }
    }
    const int count = reference.edge * reference.edge;
    const double energy = candidate.energy(count);
    if (energy < kMinVariance * count * count) return -1.0;
    // Zero-mean normalized cross-correlation tolerates a local brightness or contrast change.
    const double covariance =
        static_cast<double>(count) * dot - static_cast<double>(reference.stats.sum) * candidate.sum;
    return covariance / std::sqrt(reference.stats.energy(count) * energy);
}

PointTrackSample locatePatch(const gpu::RenderedFrame& frame, const ReferencePatch& reference,
                             PointPixel center, std::int64_t searchRadius) {
    const auto patchRadius = reference.edge / 2;
    const auto extent = searchRadius + patchRadius;
    const Bounds bounds{std::max<std::int64_t>(0, center.x - extent),
                        std::max<std::int64_t>(0, center.y - extent),
                        std::min<std::int64_t>(frame.width() - 1, center.x + extent),
                        std::min<std::int64_t>(frame.height() - 1, center.y + extent)};
    const LumaRegion region = readLuma(frame, bounds);
    const int columns = region.width - reference.edge + 1;
    const int rows = region.height - reference.edge + 1;
    std::vector<double> scores(static_cast<std::size_t>(columns) * rows);
    int bestX = 0;
    int bestY = 0;
    double best = -1.0;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            const double score = correlation(reference, region, x, y);
            scores[static_cast<std::size_t>(y) * columns + x] = score;
            if (score > best) {
                best = score;
                bestX = x;
                bestY = y;
            }
        }
    }

    double alternative = -1.0;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            // Adjacent centers belong to the same peak at integer-pixel resolution.
            if (std::max(std::abs(x - bestX), std::abs(y - bestY)) <= 1) continue;
            alternative = std::max(alternative, scores[static_cast<std::size_t>(y) * columns + x]);
        }
    }

    const double peakGap = best - alternative;
    const double confidence =
        std::clamp(std::min(best, peakGap / kFullConfidencePeakGap), 0.0, 1.0);
    PointTrackSample sample{frame.presentationTime(), std::nullopt, confidence};
    if (best >= kMinCorrelation && peakGap >= kMinPeakGap) {
        sample.pixel =
            PointPixel{bounds.left + bestX + patchRadius, bounds.top + bestY + patchRadius};
    }
    return sample;
}

Result<ReferencePatch> makeReference(gpu::Compositor& compositor, const Project& project,
                                     const PointTrackRequest& request) {
    auto rendered = renderTimelineFrame(compositor, project, request.positions.front());
    if (rendered.isError()) return err<ReferencePatch>(std::move(rendered).error());
    const auto radius = request.patchRadius;
    const auto [x, y] = request.seed;
    LumaRegion region =
        readLuma(rendered.value(), {x - radius, y - radius, x + radius, y + radius});
    ReferencePatch reference{std::move(region.pixels), {}, region.width};
    for (int pixel : reference.luma) reference.stats.add(pixel);
    const auto count = static_cast<int>(reference.luma.size());
    if (reference.stats.energy(count) < kMinVariance * count * count) {
        return err<ReferencePatch>(failedPrecondition("the seed patch has insufficient texture"));
    }
    return reference;
}

}  // namespace

Result<PointTrack> trackPoint(gpu::Compositor& compositor, const Project& project,
                              const PointTrackRequest& request) {
    const auto& positions = request.positions;
    if (positions.size() < kPointTrackMinSamples || positions.size() > kPointTrackMaxSamples) {
        return err<PointTrack>(invalidArgument("point tracking requires 2 to 24 positions"));
    }
    if (positions.front().isNegative() ||
        std::adjacent_find(positions.begin(), positions.end(), std::greater_equal<>{}) !=
            positions.end()) {
        return err<PointTrack>(invalidArgument("tracking positions must be strictly increasing "
                                               "non-negative timeline positions"));
    }
    if (request.patchRadius < kPointTrackMinPatchRadius ||
        request.patchRadius > kPointTrackMaxPatchRadius ||
        request.searchRadius < kPointTrackMinSearchRadius ||
        request.searchRadius > kPointTrackMaxSearchRadius) {
        return err<PointTrack>(invalidArgument("point tracking radii are out of range"));
    }
    const auto radius = request.patchRadius;
    const auto [x, y] = request.seed;
    if (x < radius || x >= project.canvas.width - radius || y < radius ||
        y >= project.canvas.height - radius) {
        return err<PointTrack>(invalidArgument("the seed patch must fit inside the canvas"));
    }

    auto reference = makeReference(compositor, project, request);
    if (reference.isError()) return err<PointTrack>(std::move(reference).error());
    PointTrack track{project.canvas, positions.front(), {}};
    track.samples.reserve(positions.size());
    track.samples.push_back({positions.front(), request.seed, 1.0});
    for (std::size_t i = 1; i < positions.size(); ++i) {
        PointTrackSample sample{positions[i], std::nullopt, 0.0};
        if (const auto& previous = track.samples.back().pixel; previous) {
            auto rendered = renderTimelineFrame(compositor, project, positions[i]);
            if (rendered.isError()) return err<PointTrack>(std::move(rendered).error());
            sample =
                locatePatch(rendered.value(), reference.value(), *previous, request.searchRadius);
            if (sample.pixel) track.trackedThrough = positions[i];
        }
        track.samples.push_back(sample);
    }
    return track;
}

}  // namespace palmier::services
