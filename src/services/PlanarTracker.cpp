// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/PlanarTracker.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numeric>
#include <span>
#include <utility>

#include "services/StillFrameCapture.hpp"
#include "services/TrackingPatches.hpp"

namespace palmier::services {
namespace {

constexpr std::size_t kMaxAnchors = 9;
constexpr double kMinimumTurn = 1e-5;  // In coordinates scaled by the seed quad's longest side.
constexpr double kInlierRadius = 2.0;  // Canvas pixels.

struct Coordinates {
    PlanarPoint origin;
    double scale;

    [[nodiscard]] PlanarPoint normalize(PlanarPoint point) const {
        return {(point.x - origin.x) / scale, (point.y - origin.y) / scale};
    }

    [[nodiscard]] PlanarPoint denormalize(PlanarPoint point) const {
        return {point.x * scale + origin.x, point.y * scale + origin.y};
    }
};

Coordinates coordinatesFor(const PlanarQuad& corners) {
    PlanarPoint origin{};
    for (const auto& corner : corners) {
        origin.x += corner.x / corners.size();
        origin.y += corner.y / corners.size();
    }
    const auto [minX, maxX] = std::minmax_element(corners.begin(), corners.end(),
                                                  [](auto a, auto b) { return a.x < b.x; });
    const auto [minY, maxY] = std::minmax_element(corners.begin(), corners.end(),
                                                  [](auto a, auto b) { return a.y < b.y; });
    return {origin, std::max({1.0, maxX->x - minX->x, maxY->y - minY->y})};
}

double turn(PlanarPoint a, PlanarPoint b, PlanarPoint c) {
    return (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
}

bool convexClockwise(const PlanarQuad& corners) {
    for (std::size_t i = 0; i < corners.size(); ++i) {
        if (turn(corners[i], corners[(i + 1) % corners.size()],
                 corners[(i + 2) % corners.size()]) <= kMinimumTurn) {
            return false;
        }
    }
    return true;
}

bool hasCoverage(std::span<const PlanarPoint> points, double minimumArea) {
    for (std::size_t a = 0; a < points.size(); ++a) {
        for (std::size_t b = a + 1; b < points.size(); ++b) {
            for (std::size_t c = b + 1; c < points.size(); ++c) {
                if (std::abs(turn(points[a], points[b], points[c])) >= minimumArea) return true;
            }
        }
    }
    return false;
}

PointPixel roundedPixel(PlanarPoint point) {
    return {std::llround(point.x), std::llround(point.y)};
}

PlanarPoint asPoint(PointPixel pixel) {
    return {static_cast<double>(pixel.x), static_cast<double>(pixel.y)};
}

struct Anchor {
    PlanarPoint seed;
    tracking::ReferencePatch reference;
};

PlanarPoint gridPoint(const PlanarQuad& corners, double u, double v) {
    return {std::lerp(std::lerp(corners[0].x, corners[1].x, u),
                      std::lerp(corners[3].x, corners[2].x, u), v),
            std::lerp(std::lerp(corners[0].y, corners[1].y, u),
                      std::lerp(corners[3].y, corners[2].y, u), v)};
}

bool patchInsideQuad(const PlanarQuad& corners, PointPixel center, std::int64_t radius) {
    for (const auto dx : {-radius, radius}) {
        for (const auto dy : {-radius, radius}) {
            const auto sample = asPoint({center.x + dx, center.y + dy});
            for (std::size_t i = 0; i < corners.size(); ++i) {
                if (turn(corners[i], corners[(i + 1) % corners.size()], sample) < 0.0) {
                    return false;
                }
            }
        }
    }
    return true;
}

std::optional<Anchor> selectAnchor(const gpu::RenderedFrame& frame, const PlanarQuad& corners,
                                   const Coordinates& coordinates, std::span<const Anchor> chosen,
                                   double centerU, double centerV, std::int64_t radius) {
    constexpr std::array offsets{0.0, -0.125, 0.125};
    const double spacing = static_cast<double>(radius) / coordinates.scale;
    std::optional<Anchor> best;
    double highestEnergy = 0.0;
    for (const double dv : offsets) {
        for (const double du : offsets) {
            const double u = centerU + du;
            const double v = centerV + dv;
            if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;
            const auto pixel = roundedPixel(gridPoint(corners, u, v));
            if (!patchInsideQuad(corners, pixel, radius) ||
                !tracking::patchFits({frame.width(), frame.height()}, pixel, radius)) {
                continue;
            }
            const auto seed = coordinates.normalize(asPoint(pixel));
            if (std::any_of(chosen.begin(), chosen.end(), [&](const Anchor& anchor) {
                    return std::hypot(seed.x - anchor.seed.x, seed.y - anchor.seed.y) < spacing;
                })) {
                continue;
            }
            auto reference = tracking::makeReferencePatch(frame, pixel, radius);
            if (!reference) continue;
            const double energy = reference->stats.energy(reference->edge * reference->edge);
            if (energy > highestEnergy) {
                best = Anchor{seed, std::move(*reference)};
                highestEnergy = energy;
            }
        }
    }
    return best;
}

std::vector<Anchor> seedAnchors(const gpu::RenderedFrame& frame, const PlanarQuad& corners,
                                const Coordinates& coordinates, std::int64_t radius) {
    constexpr std::array grid{0.125, 0.5, 0.875};
    std::vector<Anchor> anchors;
    anchors.reserve(kMaxAnchors);
    for (const double v : grid) {
        for (const double u : grid) {
            if (auto anchor = selectAnchor(frame, corners, coordinates, anchors, u, v, radius)) {
                anchors.push_back(std::move(*anchor));
            }
        }
    }
    return anchors;
}

// Eight free coefficients of the homography. The fixed ninth coefficient is 1, so the
// homogeneous divisor is positive at the normalized origin inside the seeded surface.
using Homography = std::array<double, 8>;
constexpr Homography kIdentity{1, 0, 0, 0, 1, 0, 0, 0};

std::optional<PlanarPoint> project(const Homography& h, PlanarPoint seed) {
    const auto [x, y] = seed;
    const double divisor = h[6] * x + h[7] * y + 1.0;
    if (divisor <= 1e-6) return std::nullopt;
    const PlanarPoint point{(h[0] * x + h[1] * y + h[2]) / divisor,
                            (h[3] * x + h[4] * y + h[5]) / divisor};
    if (!std::isfinite(point.x) || !std::isfinite(point.y)) return std::nullopt;
    return point;
}

struct Correspondence {
    PlanarPoint seed;
    PlanarPoint observed;
    double confidence;
};

std::vector<Correspondence> locateAnchors(const gpu::RenderedFrame& frame,
                                          std::span<const Anchor> anchors,
                                          const Coordinates& coordinates,
                                          const Homography& previous, std::int64_t searchRadius) {
    std::vector<Correspondence> matches;
    matches.reserve(anchors.size());
    for (const auto& anchor : anchors) {
        const auto expected = project(previous, anchor.seed);
        if (!expected) continue;
        const auto center = roundedPixel(coordinates.denormalize(*expected));
        const auto match = tracking::matchPatch(frame, anchor.reference, center, searchRadius);
        if (match.pixel) {
            auto observed = asPoint(*match.pixel);
            observed.x += match.offsetX;
            observed.y += match.offsetY;
            matches.push_back({anchor.seed, coordinates.normalize(observed), match.confidence});
        }
    }
    return matches;
}

using Equation = std::array<double, kIdentity.size() + 1>;
using LinearSystem = std::array<Equation, kIdentity.size()>;

void accumulate(LinearSystem& system, const Equation& equation) {
    for (std::size_t i = 0; i < system.size(); ++i) {
        for (std::size_t j = 0; j < equation.size(); ++j) {
            system[i][j] += equation[i] * equation[j];
        }
    }
}

std::optional<Homography> solve(LinearSystem system) {
    for (std::size_t pivot = 0; pivot < system.size(); ++pivot) {
        const auto row = system.begin() + static_cast<std::ptrdiff_t>(pivot);
        const auto largest =
            std::max_element(row, system.end(), [pivot](const auto& a, const auto& b) {
                return std::abs(a[pivot]) < std::abs(b[pivot]);
            });
        std::iter_swap(row, largest);
        const double divisor = (*row)[pivot];
        if (std::abs(divisor) < 1e-10) return std::nullopt;
        for (std::size_t j = pivot; j < row->size(); ++j) (*row)[j] /= divisor;
        for (auto other = system.begin(); other != system.end(); ++other) {
            if (other == row) continue;
            const double multiplier = (*other)[pivot];
            for (std::size_t j = pivot; j < row->size(); ++j) {
                (*other)[j] -= (*row)[j] * multiplier;
            }
        }
    }
    Homography result;
    for (std::size_t i = 0; i < result.size(); ++i) result[i] = system[i].back();
    return result;
}

std::optional<Homography> fitTransform(std::span<const Correspondence> matches,
                                       std::span<const std::size_t> indices) {
    LinearSystem system{};
    for (const auto index : indices) {
        const auto [x, y] = matches[index].seed;
        const auto [u, v] = matches[index].observed;
        accumulate(system, {x, y, 1, 0, 0, 0, -u * x, -u * y, u});
        accumulate(system, {0, 0, 0, x, y, 1, -v * x, -v * y, v});
    }
    return solve(system);
}

struct Model {
    Homography transform;
    PlanarQuad corners;
    std::vector<std::size_t> inliers;
    double residual = 0.0;
    double confidence = 0.0;
};

std::optional<Model> evaluateTransform(const Homography& transform, const PlanarQuad& seedCorners,
                                       const PlanarQuad& previousCorners,
                                       std::span<const Correspondence> matches, double scale,
                                       double maximumCornerOffset, double minimumArea,
                                       std::size_t minimumInliers) {
    Model candidate{transform, {}, {}};
    for (std::size_t i = 0; i < seedCorners.size(); ++i) {
        const auto point = project(transform, seedCorners[i]);
        if (!point || std::hypot(point->x - previousCorners[i].x, point->y - previousCorners[i].y) >
                          maximumCornerOffset) {
            return std::nullopt;
        }
        candidate.corners[i] = *point;
    }
    if (!convexClockwise(candidate.corners)) return std::nullopt;

    std::array<PlanarPoint, kMaxAnchors> coverage;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        const auto& match = matches[i];
        const auto predicted = project(transform, match.seed);
        if (!predicted) continue;
        const double dx = (predicted->x - match.observed.x) * scale;
        const double dy = (predicted->y - match.observed.y) * scale;
        const double squaredError = dx * dx + dy * dy;
        if (squaredError > kInlierRadius * kInlierRadius) continue;
        coverage[candidate.inliers.size()] = match.seed;
        candidate.inliers.push_back(i);
        candidate.residual += squaredError;
        candidate.confidence += match.confidence;
    }
    if (candidate.inliers.size() < minimumInliers ||
        !hasCoverage(std::span(coverage).first(candidate.inliers.size()), minimumArea)) {
        return std::nullopt;
    }
    return candidate;
}

std::optional<Model> estimateTransform(std::span<const Correspondence> matches,
                                       const PlanarQuad& seedCorners,
                                       const PlanarQuad& previousCorners, std::size_t anchorCount,
                                       double scale, std::int64_t searchRadius,
                                       double minimumArea) {
    const std::size_t minimumInliers = std::max(std::size_t{4}, anchorCount / 2 + 1);
    if (matches.size() < minimumInliers) return std::nullopt;
    // Allow for extrapolation beyond the visible anchors while excluding unstable fits.
    const double cornerOffset = (2.0 * searchRadius + 2.0) / scale;
    std::optional<Model> best;
    const auto consider = [&](std::span<const std::size_t> indices) {
        const auto transform = fitTransform(matches, indices);
        if (!transform) return;
        auto candidate = evaluateTransform(*transform, seedCorners, previousCorners, matches, scale,
                                           cornerOffset, minimumArea, minimumInliers);
        if (candidate && (!best || candidate->inliers.size() > best->inliers.size() ||
                          (candidate->inliers.size() == best->inliers.size() &&
                           candidate->residual < best->residual))) {
            best = std::move(candidate);
        }
    };

    // With at most nine anchors, try every four-point hypothesis deterministically.
    for (std::size_t a = 0; a + 3 < matches.size(); ++a) {
        for (std::size_t b = a + 1; b + 2 < matches.size(); ++b) {
            for (std::size_t c = b + 1; c + 1 < matches.size(); ++c) {
                for (std::size_t d = c + 1; d < matches.size(); ++d) {
                    consider(std::array{a, b, c, d});
                }
            }
        }
    }
    if (best && best->inliers.size() > 4) {
        // A least-squares refit reduces the influence of any one accepted patch center.
        const auto inliers = best->inliers;
        consider(inliers);
    }
    return best;
}

}  // namespace

Result<PlanarTrack> trackPlanar(gpu::Compositor& compositor, const Project& project,
                                const PlanarTrackRequest& request) {
    const auto& positions = request.positions;
    if (positions.size() < kPointTrackMinSamples || positions.size() > kPointTrackMaxSamples) {
        return err<PlanarTrack>(invalidArgument("planar tracking requires 2 to 24 positions"));
    }
    if (positions.front().isNegative() ||
        std::adjacent_find(positions.begin(), positions.end(), std::greater_equal<>{}) !=
            positions.end()) {
        return err<PlanarTrack>(invalidArgument("tracking positions must be strictly increasing "
                                                "non-negative timeline positions"));
    }
    if (request.patchRadius < kPointTrackMinPatchRadius ||
        request.patchRadius > kPointTrackMaxPatchRadius ||
        request.searchRadius < kPointTrackMinSearchRadius ||
        request.searchRadius > kPointTrackMaxSearchRadius) {
        return err<PlanarTrack>(invalidArgument("planar tracking radii are out of range"));
    }
    PlanarQuad corners;
    for (std::size_t i = 0; i < request.corners.size(); ++i) {
        const auto [x, y] = request.corners[i];
        if (x < 0 || y < 0 || x >= project.canvas.width || y >= project.canvas.height) {
            return err<PlanarTrack>(invalidArgument("each seed corner must be inside the canvas"));
        }
        corners[i] = asPoint(request.corners[i]);
    }
    const auto coordinates = coordinatesFor(corners);
    PlanarQuad seedCorners;
    std::transform(corners.begin(), corners.end(), seedCorners.begin(),
                   [&](PlanarPoint corner) { return coordinates.normalize(corner); });
    if (!convexClockwise(seedCorners)) {
        return err<PlanarTrack>(invalidArgument("seed corners must form a clockwise convex quad"));
    }
    // Require support spanning a meaningful share of the surface for corner extrapolation.
    const double minimumArea = 0.12 * (turn(seedCorners[0], seedCorners[1], seedCorners[2]) +
                                       turn(seedCorners[0], seedCorners[2], seedCorners[3]));
    std::vector<Anchor> anchors;
    {
        auto rendered = renderTimelineFrame(compositor, project, positions.front());
        if (rendered.isError()) return err<PlanarTrack>(std::move(rendered).error());
        anchors = seedAnchors(rendered.value(), corners, coordinates, request.patchRadius);
    }
    std::array<PlanarPoint, kMaxAnchors> coverage;
    std::transform(anchors.begin(), anchors.end(), coverage.begin(),
                   [](const Anchor& anchor) { return anchor.seed; });
    if (anchors.size() < 4 ||
        !hasCoverage(std::span(coverage).first(anchors.size()), minimumArea)) {
        return err<PlanarTrack>(failedPrecondition("the seed surface needs four or more "
                                                   "textured patches spread across the quad"));
    }

    PlanarTrack track{project.canvas, positions.front(), {}};
    track.samples.reserve(positions.size());
    track.samples.push_back({positions.front(), corners, 1.0});
    Homography previous = kIdentity;
    PlanarQuad previousCorners = seedCorners;
    for (std::size_t i = 1; i < positions.size(); ++i) {
        PlanarTrackSample sample{positions[i], std::nullopt, 0.0};
        if (track.samples.back().corners) {
            auto rendered = renderTimelineFrame(compositor, project, positions[i]);
            if (rendered.isError()) return err<PlanarTrack>(std::move(rendered).error());
            const auto matches = locateAnchors(rendered.value(), anchors, coordinates, previous,
                                               request.searchRadius);
            if (const auto model =
                    estimateTransform(matches, seedCorners, previousCorners, anchors.size(),
                                      coordinates.scale, request.searchRadius, minimumArea)) {
                previous = model->transform;
                previousCorners = model->corners;
                std::transform(model->corners.begin(), model->corners.end(), corners.begin(),
                               [&](PlanarPoint corner) { return coordinates.denormalize(corner); });
                sample.corners = corners;
                sample.confidence = model->confidence / static_cast<double>(anchors.size());
                track.trackedThrough = positions[i];
            }
        }
        track.samples.push_back(sample);
    }
    return track;
}

}  // namespace palmier::services
