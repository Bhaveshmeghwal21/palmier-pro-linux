// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_SERVICES_TRACKINGPATCHES_HPP
#define PALMIER_SERVICES_TRACKINGPATCHES_HPP

#include "services/PointTracker.hpp"

namespace palmier::gpu {
class RenderedFrame;
}

namespace palmier::services::tracking {

struct Statistics {
    int sum = 0;
    int squares = 0;

    void add(int pixel);
    [[nodiscard]] double energy(int count) const;
};

struct ReferencePatch {
    std::vector<std::uint8_t> luma;
    Statistics stats;
    int edge;
};

struct PatchMatch {
    std::optional<PointPixel> pixel;
    double confidence = 0.0;
    double offsetX = 0.0;
    double offsetY = 0.0;
};

[[nodiscard]] bool patchFits(Resolution canvas, PointPixel center, std::int64_t radius);
[[nodiscard]] std::optional<ReferencePatch> makeReferencePatch(const gpu::RenderedFrame& frame,
                                                               PointPixel center,
                                                               std::int64_t radius);
[[nodiscard]] PatchMatch matchPatch(const gpu::RenderedFrame& frame,
                                    const ReferencePatch& reference, PointPixel center,
                                    std::int64_t searchRadius);

}  // namespace palmier::services::tracking

#endif  // PALMIER_SERVICES_TRACKINGPATCHES_HPP
