// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_CORE_EFFECTANIMATION_HPP
#define PALMIER_CORE_EFFECTANIMATION_HPP

#include <string_view>
#include <vector>

#include "core/Effect.hpp"

namespace palmier {

struct Clip;

/// Numeric controls consumed by the built-in renderer that accept keyframes.
[[nodiscard]] std::vector<std::string_view> animatableEffectParameters(EffectType type);

/// Checks that a parameter track can be used by the built-in renderer.
[[nodiscard]] bool validEffectParameterKeyframes(EffectType type, std::string_view parameter,
                                                 std::span<const Keyframe> keyframes);

/// Builds a per-frame effect with evaluated values, leaving the editable model untouched.
[[nodiscard]] Effect evaluateEffect(const Effect& effect, const Clip& clip, Duration position);

}  // namespace palmier

#endif  // PALMIER_CORE_EFFECTANIMATION_HPP
