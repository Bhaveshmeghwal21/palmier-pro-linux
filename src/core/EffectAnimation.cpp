// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/EffectAnimation.hpp"

#include <algorithm>
#include <cmath>

#include "core/Clip.hpp"

namespace palmier {

std::vector<std::string_view> animatableEffectParameters(EffectType type) {
    std::vector<std::string_view> grade;
    switch (type) {
        case EffectType::Brightness:
        case EffectType::Contrast:
            return {"mix", "amount"};
        case EffectType::Blur:
            return {"mix", "radius"};
        case EffectType::CropTransform:
            return {"mix", "cropLeft", "cropTop", "cropRight", "cropBottom"};
        case EffectType::ColorGrade:
        case EffectType::SecondaryGrade:
            grade = {"mix", "lift"};
            grade.insert(grade.end(), kColorGradeParameterNames.begin(),
                         kColorGradeParameterNames.end());
            grade.insert(grade.end(), kColorWheelParameterNames.begin(),
                         kColorWheelParameterNames.end());
            if (type == EffectType::SecondaryGrade) {
                grade.insert(grade.end(), kQualifierParameterNames.begin(),
                             kQualifierParameterNames.end());
            }
            return grade;
        case EffectType::Denoise:
            return {"mix", "strength", "radius"};
        case EffectType::ChromaKey:
            return {"mix", "keyR", "keyG", "keyB", "tolerance", "softness", "spill"};
        case EffectType::CornerPin:
            return {"mix",         "topLeftX",    "topLeftY",     "topRightX",   "topRightY",
                    "bottomLeftX", "bottomLeftY", "bottomRightX", "bottomRightY"};
        case EffectType::ShapeMask:
            return {"mix", "centerX", "centerY", "width", "height", "feather"};
        case EffectType::InvertColors:
        case EffectType::ToneCurve:
        case EffectType::Lut:
            return {"mix"};
        case EffectType::Custom:
            return {};
    }
    return {};
}

bool validEffectParameterKeyframes(EffectType type, std::string_view parameter,
                                   std::span<const Keyframe> keyframes) {
    const auto names = animatableEffectParameters(type);
    return std::ranges::find(names, parameter) != names.end() &&
           std::ranges::all_of(keyframes, [](const Keyframe& frame) {
               return !frame.time.isNegative() && std::isfinite(frame.value) &&
                      frame.hasValidInterpolation();
           });
}

Effect evaluateEffect(const Effect& effect, const Clip& clip, Duration position) {
    Effect evaluated{effect.id, effect.type, effect.parameters};
    evaluated.resourcePath = effect.resourcePath;
    for (const auto& [parameter, track] : effect.parameterKeyframes) {
        Duration time = position;
        if (track.timeDomain == KeyframeTimeDomain::Clip) {
            time = position - clip.timelineStart;
        } else if (track.timeDomain == KeyframeTimeDomain::Source) {
            time = clip.sourcePositionAt(position);
        }
        const auto value = evaluateKeyframeTrack(track.points, time);
        if (value && std::isfinite(*value)) {
            evaluated.parameters[parameter] = *value;
        }
    }
    return evaluated;
}

}  // namespace palmier
