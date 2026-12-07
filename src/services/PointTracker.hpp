// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_SERVICES_POINTTRACKER_HPP
#define PALMIER_SERVICES_POINTTRACKER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "core/Duration.hpp"
#include "core/Resolution.hpp"
#include "core/Result.hpp"

namespace palmier {
struct Project;
namespace gpu {
class Compositor;
}
namespace services {

inline constexpr std::size_t kPointTrackMinSamples = 2;
inline constexpr std::size_t kPointTrackMaxSamples = 24;
inline constexpr std::int64_t kPointTrackMinPatchRadius = 2;
inline constexpr std::int64_t kPointTrackMaxPatchRadius = 10;
inline constexpr std::int64_t kPointTrackMinSearchRadius = 1;
inline constexpr std::int64_t kPointTrackMaxSearchRadius = 48;

/// A zero-based pixel index in the full composited canvas, with top-left origin.
struct PointPixel {
    std::int64_t x = 0;
    std::int64_t y = 0;
};

struct PointTrackRequest {
    std::vector<Duration> positions;
    PointPixel seed;
    std::int64_t patchRadius = 6;
    std::int64_t searchRadius = 24;
};

struct PointTrackSample {
    Duration position;
    std::optional<PointPixel> pixel;  ///< Absent from the first lost sample onward.
    double confidence = 0.0;
};

struct PointTrack {
    Resolution canvas;
    Duration trackedThrough;
    std::vector<PointTrackSample> samples;
};

/// Search for the initial luma patch around the last matched location at each exact position.
/// Low texture or ambiguous matches end the track. A render error is returned to the caller.
[[nodiscard]] Result<PointTrack> trackPoint(gpu::Compositor& compositor, const Project& project,
                                            const PointTrackRequest& request);

}  // namespace services
}  // namespace palmier

#endif  // PALMIER_SERVICES_POINTTRACKER_HPP
