// SPDX-License-Identifier: GPL-3.0-or-later
//
// core/Keyframes.cpp — the keyframe arithmetic declared in the header.

#include "core/Keyframes.hpp"

#include <algorithm>
#include <cmath>

namespace palmier {
namespace {

/// Smoothstep: eased at both ends, with zero derivative at 0 and 1.
[[nodiscard]] double smoothstep(double t) noexcept { return t * t * (3.0 - 2.0 * t); }

[[nodiscard]] double cubicCoordinate(double t, double first, double second) noexcept {
    const double inverse = 1.0 - t;
    return 3.0 * inverse * inverse * t * first + 3.0 * inverse * t * t * second + t * t * t;
}

[[nodiscard]] double bezierProgress(double time, const BezierControlPoints& points) noexcept {
    // A legal x curve is monotone. Bisect to solve x(t) = time even at horizontal tangents.
    double lower = 0.0;
    double upper = 1.0;
    for (int iteration = 0; iteration < 32; ++iteration) {
        const double t = (lower + upper) * 0.5;
        const double x = cubicCoordinate(t, points.x1, points.x2);
        if (x == time) return cubicCoordinate(t, points.y1, points.y2);
        if (x < time) {
            lower = t;
        } else {
            upper = t;
        }
    }
    return cubicCoordinate((lower + upper) * 0.5, points.y1, points.y2);
}

}  // namespace

const std::vector<AnimatableProperty>& allAnimatableProperties() {
    static const std::vector<AnimatableProperty> all = {
        AnimatableProperty::Opacity, AnimatableProperty::Gain,
        AnimatableProperty::CenterX, AnimatableProperty::CenterY,
        AnimatableProperty::Scale,   AnimatableProperty::RotationDegrees};
    return all;
}

std::string_view animatablePropertyName(AnimatableProperty property) noexcept {
    switch (property) {
        case AnimatableProperty::Opacity:
            return "opacity";
        case AnimatableProperty::Gain:
            return "gain";
        case AnimatableProperty::CenterX:
            return "centerX";
        case AnimatableProperty::CenterY:
            return "centerY";
        case AnimatableProperty::Scale:
            return "scale";
        case AnimatableProperty::RotationDegrees:
            return "rotationDegrees";
    }
    return "opacity";
}

std::optional<AnimatableProperty> parseAnimatableProperty(std::string_view name) {
    for (const AnimatableProperty candidate : allAnimatableProperties()) {
        if (animatablePropertyName(candidate) == name) return candidate;
    }
    return std::nullopt;
}

std::string_view interpolationName(Interpolation interpolation) noexcept {
    switch (interpolation) {
        case Interpolation::Linear:
            return "linear";
        case Interpolation::Smooth:
            return "smooth";
        case Interpolation::Hold:
            return "hold";
        case Interpolation::Bezier:
            return "bezier";
    }
    return "linear";
}

std::optional<Interpolation> parseInterpolation(std::string_view name) {
    if (name == "linear") return Interpolation::Linear;
    if (name == "smooth") return Interpolation::Smooth;
    if (name == "hold") return Interpolation::Hold;
    if (name == "bezier") return Interpolation::Bezier;
    return std::nullopt;
}

bool BezierControlPoints::isValid() const noexcept {
    return x1 >= 0.0 && x1 <= 1.0 && x2 >= 0.0 && x2 <= 1.0 && std::isfinite(y1) &&
           std::isfinite(y2);
}

bool Keyframe::hasValidInterpolation() const noexcept {
    if (interpolation == Interpolation::Bezier) return bezier && bezier->isValid();
    return !bezier;
}

void sortKeyframes(std::vector<Keyframe>& keyframes) {
    // Stable, so that among keyframes sharing a time the LAST one given survives the dedupe below —
    // which is what a caller re-keying an instant means by sending it again.
    std::stable_sort(keyframes.begin(), keyframes.end(),
                     [](const Keyframe& a, const Keyframe& b) { return a.time < b.time; });

    // Keep the last of each run of equal times.
    std::vector<Keyframe> deduped;
    deduped.reserve(keyframes.size());
    for (std::size_t i = 0; i < keyframes.size(); ++i) {
        const bool lastOfItsTime =
            i + 1 == keyframes.size() || keyframes[i + 1].time != keyframes[i].time;
        if (lastOfItsTime) deduped.push_back(keyframes[i]);
    }
    keyframes = std::move(deduped);
}

std::optional<double> evaluateKeyframeTrack(const KeyframeTrack& track, Duration position) {
    return evaluateKeyframeTrack(track.keyframes, position);
}

std::optional<double> evaluateKeyframeTrack(std::span<const Keyframe> keyframes,
                                            Duration position) {
    if (keyframes.empty()) return std::nullopt;
    if (track.keyframes.size() == 1) return track.keyframes.front().value;

    // Outside the keyframed span the nearest value holds, rather than the property falling to an
    // implied zero: a clip keyframed only over its first second should stay where the last keyframe
    // left it for the rest of its length.
    if (position <= keyframes.front().time) return keyframes.front().value;
    if (position >= keyframes.back().time) return keyframes.back().value;

    // The first keyframe at or after `position`. The bounds above guarantee this is neither begin()
    // nor end(), so `previous` is always valid.
    const auto next =
        std::lower_bound(keyframes.begin(), keyframes.end(), position,
                         [](const Keyframe& frame, Duration p) { return frame.time < p; });
    if (position == next->time) return next->value;
    const auto previous = std::prev(next);
    if (previous->interpolation == Interpolation::Hold) return previous->value;

    const std::int64_t span = next->time.ticks() - previous->time.ticks();
    if (span <= 0) return next->value;  // coincident times; sortKeyframes should have removed these

    const double t = std::clamp(
        static_cast<double>(position.ticks() - previous->time.ticks()) / static_cast<double>(span),
        0.0, 1.0);
    // The segment's shape is held on its EARLIER keyframe, so `previous` decides.
    double eased = t;
    if (previous->interpolation == Interpolation::Smooth) {
        eased = smoothstep(t);
    } else if (previous->interpolation == Interpolation::Bezier &&
               previous->hasValidInterpolation()) {
        eased = bezierProgress(t, *previous->bezier);
    }
    return previous->value + (next->value - previous->value) * eased;
}

double evaluateProperty(const std::vector<KeyframeTrack>& tracks, AnimatableProperty property,
                        Duration position, double fallback) {
    for (const KeyframeTrack& track : tracks) {
        if (track.property != property) continue;
        if (const std::optional<double> value = evaluateKeyframeTrack(track, position)) {
            return *value;
        }
    }
    return fallback;
}

bool hasAnyKeyframes(const std::vector<KeyframeTrack>& tracks) noexcept {
    return std::any_of(tracks.begin(), tracks.end(),
                       [](const KeyframeTrack& track) { return !track.isEmpty(); });
}

}  // namespace palmier
