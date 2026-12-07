// SPDX-License-Identifier: GPL-3.0-or-later
//
// core/Clip.hpp — a single media segment placed on a track.
//
// A Clip references a media asset and positions a source range on the timeline
// (design.md Data Models). Its fields:
//   * id            — stable per-clip identity (ClipId).
//   * assetRef      — the media asset this clip draws from (must resolve in
//                     Project.assets), UNLESS textStyle is present (see below).
//   * timelineStart — where the clip begins on the timeline.
//   * sourceIn      — in-point within the source media.
//   * sourceOut     — out-point within the source media (must exceed sourceIn).
//   * effects       — ordered per-clip effects.
//   * transitionIn  — optional incoming transition at the clip's leading edge.
//   * gain          — audio gain; 1.0 = unity, must be >= 0.
//   * opacity       — video opacity in [0, 1].
//   * textStyle     — present iff this is a text clip (usable-editor task 12;
//                     Requirement 9), carrying the string, font, colour,
//                     alignment and screen position TextStyle.hpp declares.
//                     Such a clip must sit on a TrackKind::Text track and is
//                     exempt from the assetRef-resolves-in-Project.assets rule
//                     (ProjectValidation): text has no source media to
//                     reference, so sourceIn/sourceOut still carry the clip's
//                     on-screen duration exactly as for any other clip, but
//                     assetRef is simply unused. See TextStyle.hpp for why a
//                     text clip is this — an ordinary Clip with one extra
//                     optional field — rather than a parallel type.
//   * captionText   — present iff this is a caption cue (usable-editor task 13;
//                     Requirement 10): a plain string, with no styling of its
//                     own (Requirement 10 asks for none). Such a clip must sit
//                     on a TrackKind::Caption track, for the identical reason
//                     a text clip must sit on a TrackKind::Text one, and is
//                     equally exempt from the assetRef rule. A caption cue's
//                     timelineStart/sourceIn/sourceOut are its cue timing —
//                     Requirement 10.2's "retime" operation is exactly a
//                     change to those two fields in one undoable edit.
//
// Validation rules (enforced in ProjectValidation): sourceOut > sourceIn, the clip
// duration equals sourceOut - sourceIn, opacity in [0,1], gain >= 0, and — when
// textStyle is present — the style's own fields are well-formed
// (TextStyle::isValid()) instead of assetRef resolving into Project.assets.
//
// ClipId is the identity primitive for clips; like Track/Project ids it is a Uuid
// (see Uuid.hpp), exposed as a named alias so signatures such as
// TimelineEngine::clip(ClipId) read intently.

#ifndef PALMIER_CORE_CLIP_HPP
#define PALMIER_CORE_CLIP_HPP

#include <array>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Duration.hpp"
#include "core/Effect.hpp"
#include "core/MediaAssetRef.hpp"
#include "core/TextStyle.hpp"
#include "core/ClipGeometry.hpp"
#include "core/Keyframes.hpp"
#include "core/Transition.hpp"
#include "core/Uuid.hpp"

namespace palmier {

/// Stable identity of a clip. Shares the Uuid identity primitive.
using ClipId = Uuid;

enum class BlendMode { Normal, Multiply, Screen, Overlay, Add, Difference };

inline constexpr std::array<std::pair<BlendMode, std::string_view>, 6> kBlendModes{{
    {BlendMode::Normal, "normal"},
    {BlendMode::Multiply, "multiply"},
    {BlendMode::Screen, "screen"},
    {BlendMode::Overlay, "overlay"},
    {BlendMode::Add, "add"},
    {BlendMode::Difference, "difference"},
}};

[[nodiscard]] constexpr std::string_view blendModeName(BlendMode mode) noexcept {
    for (const auto& [candidate, name] : kBlendModes) {
        if (candidate == mode) return name;
    }
    return "normal";
}

[[nodiscard]] constexpr std::optional<BlendMode> parseBlendMode(std::string_view name) noexcept {
    for (const auto& [mode, candidate] : kBlendModes) {
        if (candidate == name) return mode;
    }
    return std::nullopt;
}

struct Clip {
    ClipId                    id;
    MediaAssetRef             assetRef;
    Duration                  timelineStart; ///< Position on the timeline.
    Duration                  sourceIn;      ///< In-point within the source.
    Duration                  sourceOut;     ///< Out-point within the source.
    std::vector<Effect>       effects;
    std::optional<Transition> transitionIn;
    double                    gain = 1.0;    ///< Audio gain; unity = 1.0.
    double                    opacity = 1.0; ///< Video opacity in [0, 1].
    /// Where the picture sits on the canvas. The default is the aspect-preserving fit.
    Transform transform{};
    /// Ramps at the clip's own edges, applied to both video opacity and audio gain.
    Duration fadeIn{Duration::zero()};
    Duration fadeOut{Duration::zero()};
    /// Playback rate. 1.0 plays the source at its own rate; 2.0 plays it twice as fast, so the
    /// clip occupies half as much timeline as its source span, and 0.5 half as fast, so it
    /// occupies twice as much. Must be positive; ProjectValidation rejects anything else.
    double speed = kUnitSpeed;
    /// Animated properties. Empty for an unanimated clip, which is every clip that predates
    /// this and behaves exactly as it did.
    std::vector<KeyframeTrack> keyframes;
    std::optional<TextStyle>  textStyle;     ///< Present iff this is a text clip.
    std::optional<std::string> captionText;  ///< Present iff this is a caption cue.
    BlendMode blendMode{BlendMode::Normal};  ///< How the picture combines with lower layers.

    /// Duration occupied on the timeline: the source span rescaled by `speed`.
    ///
    /// Every reader of a clip's length goes through here, which is why speed did not have to be
    /// threaded through the edit commands, the overlap rules, the ripple operations or the UI: they
    /// ask how long the clip is and get an answer that already accounts for it. Only code
    /// converting a timeline instant into a source instant needs to know speed by name.
    [[nodiscard]] Duration duration() const noexcept {
        return timelineLengthForSource(sourceOut - sourceIn, speed);
    }

    /// End position on the timeline: timelineStart + duration().
    [[nodiscard]] Duration timelineEnd() const noexcept { return timelineStart + duration(); }

    /// Media time played at a timeline position, including the in-point and playback speed.
    [[nodiscard]] constexpr Duration sourcePositionAt(Duration position) const noexcept {
        return sourceIn + sourceDeltaForTimeline(position - timelineStart, speed);
    }

    /// True iff this clip is a text clip (Requirement 9) rather than a media
    /// clip. A short, self-documenting alternative to spelling out
    /// `textStyle.has_value()` at every call site that needs to branch on it.
    [[nodiscard]] bool isTextClip() const noexcept { return textStyle.has_value(); }

    /// True iff this clip is a caption cue (Requirement 10) rather than a media
    /// clip.
    [[nodiscard]] bool isCaptionCue() const noexcept { return captionText.has_value(); }
};

} // namespace palmier

#endif // PALMIER_CORE_CLIP_HPP
