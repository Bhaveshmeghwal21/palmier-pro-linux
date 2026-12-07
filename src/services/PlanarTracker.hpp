// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_SERVICES_PLANARTRACKER_HPP
#define PALMIER_SERVICES_PLANARTRACKER_HPP

#include <array>

#include "services/PointTracker.hpp"

namespace palmier::services {

struct PlanarPoint {
    double x = 0.0;
    double y = 0.0;
};

using PlanarQuad = std::array<PlanarPoint, 4>;

struct PlanarTrackRequest {
    std::vector<Duration> positions;
    std::array<PointPixel, 4> corners;  ///< Clockwise from top left, in canvas pixels.
    std::int64_t patchRadius = 6;
    std::int64_t searchRadius = 24;
};

struct PlanarTrackSample {
    Duration position;
    std::optional<PlanarQuad> corners;
    double confidence = 0.0;
};

struct PlanarTrack {
    Resolution canvas;
    Duration trackedThrough;
    std::vector<PlanarTrackSample> samples;
};

/// Follow a seeded surface with a projective transform fitted to distributed luma matches.
/// An underconstrained or ambiguous fit ends the track. Frame render errors are propagated.
[[nodiscard]] Result<PlanarTrack> trackPlanar(gpu::Compositor& compositor, const Project& project,
                                              const PlanarTrackRequest& request);

}  // namespace palmier::services

#endif  // PALMIER_SERVICES_PLANARTRACKER_HPP
