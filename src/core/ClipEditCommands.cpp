// SPDX-License-Identifier: GPL-3.0-or-later
//
// core/ClipEditCommands.cpp — the clip structural edits: add, delete, move, trim, split and reorder.
//
// Split out of core/EditCommands.cpp, which held all 24 command implementations in
// one 1583-line translation unit. Every definition below was moved rather than
// rewritten. The commands are declared in the public core/EditCommands.hpp, which
// is unchanged; the helpers they share are in core/EditCommandSupport.hpp.

#include "core/EditCommands.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/EditCommandSupport.hpp"
#include "core/Error.hpp"
#include "core/Project.hpp"
#include "core/Track.hpp"

namespace palmier {

using namespace palmier::detail;  // NOLINT(google-build-using-namespace)

// ===========================================================================
// AddClipCommand
// ===========================================================================

AddClipCommand::AddClipCommand(Uuid trackId, Clip clip)
    : trackId_(trackId), clip_(std::move(clip)) {}

Result<void> AddClipCommand::apply(Project& project) {
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("AddClipCommand: track " + idLabel(trackId_) + " not found"));
    }

    // Register the clip's asset in the project asset table if it is not already
    // resolvable there, so the clip's assetRef resolves (project validation rule).
    // Project.assets is the ONLY asset table a saved document carries, so an asset
    // known merely to a session-level MediaManager (as an imported asset is) would
    // otherwise produce a document that validateProject rejects on load. Doing it
    // here makes that impossible for every caller that places a clip, not just for
    // one import path. Resolution is by assetId, so a ref already in the table adds
    // nothing; the nil identity is never added, because it cannot be catalogued
    // when the library is rebuilt from the document.
    assetAdded_ = false;
    if (clip_.assetRef.isValid() &&
        std::none_of(project.assets.begin(), project.assets.end(),
                     [this](const MediaAssetRef& a) { return a == clip_.assetRef; })) {
        project.assets.push_back(clip_.assetRef);
        assetAdded_ = true;
    }

    // Insert keeping the track ordered by timelineStart: before the first clip
    // that starts strictly later than the new clip.
    auto pos = std::find_if(track->clips.begin(), track->clips.end(), [&](const Clip& existing) {
        return existing.timelineStart > clip_.timelineStart;
    });
    track->clips.insert(pos, clip_);
    return ok();
}

Result<void> AddClipCommand::revert(Project& project) {
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("AddClipCommand: track " + idLabel(trackId_) + " not found"));
    }
    auto& clips = track->clips;
    clips.erase(
        std::remove_if(clips.begin(), clips.end(), [&](const Clip& c) { return c.id == clip_.id; }),
        clips.end());

    // Undo the asset registration too, and ONLY when this command performed it, so
    // revert() is an exact inverse and an asset another clip still references (or
    // one the table already carried) is never removed.
    if (assetAdded_) {
        auto& assets = project.assets;
        assets.erase(std::remove_if(assets.begin(), assets.end(),
                                    [this](const MediaAssetRef& a) { return a == clip_.assetRef; }),
                     assets.end());
        assetAdded_ = false;
    }
    return ok();
}

// ===========================================================================
// DeleteClipCommand
// ===========================================================================

DeleteClipCommand::DeleteClipCommand(ClipId clipId) : clipId_(clipId) {}

Result<void> DeleteClipCommand::apply(Project& project) {
    std::optional<ClipLocation> loc = findClip(project, clipId_);
    if (!loc) {
        return err(notFound("DeleteClipCommand: clip " + idLabel(clipId_) + " not found"));
    }

    trackId_ = loc->track->id;
    index_ = loc->index;
    removed_ = loc->track->clips[loc->index];
    loc->track->clips.erase(loc->track->clips.begin() + static_cast<std::ptrdiff_t>(loc->index));
    return ok();
}

Result<void> DeleteClipCommand::revert(Project& project) {
    if (!removed_) {
        return err(failedPrecondition("DeleteClipCommand: revert before a successful apply"));
    }
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("DeleteClipCommand: track " + idLabel(trackId_) + " not found"));
    }
    const std::size_t index = std::min(index_, track->clips.size());
    track->clips.insert(track->clips.begin() + static_cast<std::ptrdiff_t>(index), *removed_);
    return ok();
}

// ===========================================================================
// MoveClipCommand
// ===========================================================================

MoveClipCommand::MoveClipCommand(ClipId clipId, Duration newStart)
    : clipId_(clipId), newStart_(newStart) {}

Result<void> MoveClipCommand::apply(Project& project) {
    std::optional<ClipLocation> loc = findClip(project, clipId_);
    if (!loc) {
        return err(notFound("MoveClipCommand: clip " + idLabel(clipId_) + " not found"));
    }
    if (newStart_.isNegative()) {
        return err(failedPrecondition("MoveClipCommand: destination position must be >= 0"));
    }

    Track* track = loc->track;
    trackId_ = track->id;
    priorClips_ = track->clips;  // capture for an exact revert / rollback
    captured_ = true;

    // Move the clip and restore the track's timelineStart ordering.
    track->clips[loc->index].timelineStart = newStart_;
    std::stable_sort(track->clips.begin(), track->clips.end(), [](const Clip& a, const Clip& b) {
        return a.timelineStart < b.timelineStart;
    });

    // Requirement 2.3: an overlapping drop is rejected and the clip retained at
    // its original position, so the editor can indicate the drop is invalid.
    if (!trackOrderedAndNonOverlapping(*track)) {
        track->clips = priorClips_;
        return err(failedPrecondition(
            "MoveClipCommand: destination overlaps an existing clip on the track; "
            "move rejected"));
    }
    return ok();
}

Result<void> MoveClipCommand::revert(Project& project) {
    if (!captured_) {
        return err(failedPrecondition("MoveClipCommand: revert before a successful apply"));
    }
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("MoveClipCommand: track " + idLabel(trackId_) + " not found"));
    }
    track->clips = priorClips_;
    return ok();
}

// ===========================================================================
// TrimClipCommand
// ===========================================================================

TrimClipCommand::TrimClipCommand(ClipId clipId, Edge edge, Duration newBoundary, FrameRate fps,
                                 Duration sourceDuration)
    : clipId_(clipId),
      edge_(edge),
      newBoundary_(newBoundary),
      fps_(fps),
      sourceDuration_(sourceDuration) {}

Result<void> TrimClipCommand::apply(Project& project) {
    std::optional<ClipLocation> loc = findClip(project, clipId_);
    if (!loc) {
        return err(notFound("TrimClipCommand: clip " + idLabel(clipId_) + " not found"));
    }
    Clip& clip = loc->track->clips[loc->index];

    // The minimum clip duration is one frame at the timeline rate; fall back to a
    // single tick if the rate is not usable so the clip still stays non-empty.
    Duration minDuration = fps_.isValid() ? fps_.frameDuration() : Duration::fromNanoseconds(1);
    if (!minDuration.isPositive()) {
        minDuration = Duration::fromNanoseconds(1);
    }
    // The minimum is a SOURCE length, and one timeline frame costs `speed` frames of source, so
    // the bound has to be scaled or a clip at speed 2 could be trimmed to half a timeline frame.
    minDuration = sourceDeltaForTimeline(minDuration, clip.speed);
    if (!minDuration.isPositive()) {
        minDuration = Duration::fromNanoseconds(1);
    }
    if (sourceDuration_ < minDuration) {
        return err(failedPrecondition(
            "TrimClipCommand: source duration is shorter than the one-frame minimum"));
    }

    // Capture prior edge state for an exact revert.
    priorSourceIn_ = clip.sourceIn;
    priorSourceOut_ = clip.sourceOut;
    priorTimelineStart_ = clip.timelineStart;
    captured_ = true;

    if (edge_ == Edge::End) {
        // New out-point in [sourceIn + 1 frame, sourceDuration]; start unchanged.
        const Duration lo = clip.sourceIn + minDuration;
        if (lo > sourceDuration_) {
            return err(failedPrecondition(
                "TrimClipCommand: cannot keep a one-frame minimum within the source"));
        }
        clip.sourceOut = clampDuration(newBoundary_, lo, sourceDuration_);
    } else {
        // New in-point in [0, sourceOut - 1 frame]; shift the clip so the
        // retained content keeps its position on the timeline.
        const Duration hi = clip.sourceOut - minDuration;
        if (hi.isNegative()) {
            return err(failedPrecondition(
                "TrimClipCommand: cannot keep a one-frame minimum within the source"));
        }
        const Duration newIn = clampDuration(newBoundary_, Duration::zero(), hi);
        const Duration delta = newIn - clip.sourceIn;
        clip.sourceIn = newIn;
        Duration newStart = clip.timelineStart + delta;
        if (newStart.isNegative()) {
            newStart = Duration::zero();  // keep timelineStart within the valid range
        }
        clip.timelineStart = newStart;
    }
    return ok();
}

Result<void> TrimClipCommand::revert(Project& project) {
    if (!captured_) {
        return err(failedPrecondition("TrimClipCommand: revert before a successful apply"));
    }
    std::optional<ClipLocation> loc = findClip(project, clipId_);
    if (!loc) {
        return err(notFound("TrimClipCommand: clip " + idLabel(clipId_) + " not found"));
    }
    Clip& clip = loc->track->clips[loc->index];
    clip.sourceIn = priorSourceIn_;
    clip.sourceOut = priorSourceOut_;
    clip.timelineStart = priorTimelineStart_;
    return ok();
}

// ===========================================================================
// SlipClipCommand and RollEditCommand
// ===========================================================================

SlipClipCommand::SlipClipCommand(ClipId clipId, Duration sourceDelta, Duration sourceDuration)
    : clipId_(clipId), sourceDelta_(sourceDelta), sourceDuration_(sourceDuration) {}

Result<void> SlipClipCommand::apply(Project& project) {
    const auto location = findClip(project, clipId_);
    if (!location) return err(notFound("slip: clip " + idLabel(clipId_) + " not found"));
    Clip& clip = location->track->clips[location->index];
    if (clip.isTextClip() || clip.isCaptionCue()) {
        return err(failedPrecondition("slip requires a media clip"));
    }
    if (clip.sourceIn.isNegative() || clip.sourceOut > sourceDuration_ ||
        sourceDelta_ < -clip.sourceIn || sourceDelta_ > sourceDuration_ - clip.sourceOut) {
        return err(outOfRange("slip exceeds the clip's available source handles"));
    }
    priorSourceIn_ = clip.sourceIn;
    priorSourceOut_ = clip.sourceOut;
    clip.sourceIn += sourceDelta_;
    clip.sourceOut += sourceDelta_;
    return ok();
}

Result<void> SlipClipCommand::revert(Project& project) {
    if (!priorSourceIn_) return err(failedPrecondition("slip has not been applied"));
    const auto location = findClip(project, clipId_);
    if (!location) return err(notFound("slip: clip " + idLabel(clipId_) + " not found"));
    Clip& clip = location->track->clips[location->index];
    clip.sourceIn = *priorSourceIn_;
    clip.sourceOut = priorSourceOut_;
    return ok();
}

namespace {

// Round-trip the mapping before changing either clip. At slow speeds, adjacent
// source ticks can fall several timeline ticks apart.
std::optional<Duration> exactSourceSpan(Duration timelineSpan, double speed) {
    constexpr double limit = static_cast<double>(std::numeric_limits<std::int64_t>::max());
    const double scaled = static_cast<double>(timelineSpan.nanoseconds()) * speed;
    if (!isUsableSpeed(speed) || scaled < 0.5 || scaled >= limit) return std::nullopt;
    const Duration sourceSpan = sourceDeltaForTimeline(timelineSpan, speed);
    if (static_cast<double>(sourceSpan.nanoseconds()) * (1.0 / speed) >= limit ||
        timelineLengthForSource(sourceSpan, speed) != timelineSpan) {
        return std::nullopt;
    }
    return sourceSpan;
}

}  // namespace

RollEditCommand::RollEditCommand(ClipId leftClipId, ClipId rightClipId, Duration boundary,
                                 Duration leftSourceDuration)
    : leftClipId_(leftClipId),
      rightClipId_(rightClipId),
      boundary_(boundary),
      leftSourceDuration_(leftSourceDuration) {}

Result<void> RollEditCommand::apply(Project& project) {
    const auto leftLocation = findClip(project, leftClipId_);
    const auto rightLocation = findClip(project, rightClipId_);
    if (!leftLocation || !rightLocation) return err(notFound("roll: clip not found"));
    if (leftLocation->track != rightLocation->track ||
        leftLocation->index + 1 != rightLocation->index) {
        return err(failedPrecondition("roll requires consecutive clips on the same track"));
    }
    auto& clips = leftLocation->track->clips;
    Clip& left = clips[leftLocation->index];
    Clip& right = clips[rightLocation->index];
    if (left.isTextClip() || left.isCaptionCue() || right.isTextClip() || right.isCaptionCue()) {
        return err(failedPrecondition("roll requires two media clips"));
    }
    if (left.timelineEnd() != right.timelineStart ||
        (right.transitionIn && right.transitionIn->duration.isPositive())) {
        return err(failedPrecondition("roll requires a shared cut without a transition"));
    }

    const Duration rightEnd = right.timelineEnd();
    if (boundary_ <= left.timelineStart || boundary_ >= rightEnd) {
        return err(outOfRange("roll boundary must leave both clips on the timeline"));
    }
    if ((leftLocation->index > 0 && boundary_ < clips[leftLocation->index - 1].timelineEnd()) ||
        (rightLocation->index + 1 < clips.size() &&
         boundary_ > clips[rightLocation->index + 1].timelineStart)) {
        return err(failedPrecondition("roll boundary crosses an adjoining transition"));
    }
    const Duration minimum =
        std::max(project.timelineFps.frameDuration(), Duration::fromNanoseconds(1));
    const Duration leftSpan = boundary_ - left.timelineStart;
    const Duration rightSpan = rightEnd - boundary_;
    if (leftSpan < minimum || rightSpan < minimum) {
        return err(outOfRange("roll must leave at least one timeline frame per clip"));
    }
    if (boundary_ == right.timelineStart) {
        if (left.sourceIn.isNegative() || left.sourceOut > leftSourceDuration_ ||
            right.sourceIn.isNegative()) {
            return err(outOfRange("roll exceeds the clips' available source handles"));
        }
        prior_ = PriorCut{left.sourceOut, right.sourceIn, right.timelineStart};
        return ok();
    }

    const auto leftSourceSpan = exactSourceSpan(leftSpan, left.speed);
    const auto rightSourceSpan = exactSourceSpan(rightSpan, right.speed);
    if (!leftSourceSpan || !rightSourceSpan) {
        return err(outOfRange("roll boundary cannot be represented at the clips' playback speeds"));
    }
    if (left.sourceIn.isNegative() || left.sourceIn > leftSourceDuration_ ||
        *leftSourceSpan > leftSourceDuration_ - left.sourceIn ||
        *rightSourceSpan > right.sourceOut) {
        return err(outOfRange("roll exceeds the clips' available source handles"));
    }

    prior_ = PriorCut{left.sourceOut, right.sourceIn, right.timelineStart};
    left.sourceOut = left.sourceIn + *leftSourceSpan;
    right.sourceIn = right.sourceOut - *rightSourceSpan;
    right.timelineStart = boundary_;
    return ok();
}

Result<void> RollEditCommand::revert(Project& project) {
    if (!prior_) return err(failedPrecondition("roll has not been applied"));
    const auto leftLocation = findClip(project, leftClipId_);
    const auto rightLocation = findClip(project, rightClipId_);
    if (!leftLocation || !rightLocation) return err(notFound("roll: clip not found"));
    Clip& left = leftLocation->track->clips[leftLocation->index];
    Clip& right = rightLocation->track->clips[rightLocation->index];
    left.sourceOut = prior_->leftSourceOut;
    right.sourceIn = prior_->rightSourceIn;
    right.timelineStart = prior_->rightTimelineStart;
    return ok();
}

// ===========================================================================
// SplitClipCommand
// ===========================================================================

SplitClipCommand::SplitClipCommand(ClipId clipId, Duration playhead)
    : clipId_(clipId), playhead_(playhead) {}

Result<void> SplitClipCommand::apply(Project& project) {
    std::optional<ClipLocation> loc = findClip(project, clipId_);
    if (!loc) {
        return err(notFound("SplitClipCommand: clip " + idLabel(clipId_) + " not found"));
    }
    Track* track = loc->track;
    const Clip original = track->clips[loc->index];

    // Requirement 2.6: the playhead must fall strictly inside the clip. At or
    // outside a boundary there is nothing to split — fail without mutating.
    if (playhead_ <= original.timelineStart || playhead_ >= original.timelineEnd()) {
        return err(failedPrecondition(
            "SplitClipCommand: playhead is not within the clip; nothing to split"));
    }

    // Offset from the clip's leading edge. The timeline offset and the source offset differ by
    // the clip's speed: a clip at speed 2 consumes two seconds of source per second of timeline,
    // so a split one second in cuts the source two seconds in.
    const Duration timelineOffset = playhead_ - original.timelineStart;
    const Duration offset = sourceDeltaForTimeline(timelineOffset, original.speed);

    // The playhead check above is in TIMELINE space; the cut happens in SOURCE space. At unit
    // speed those are the same number, so one check covered both. Below unit speed the clip
    // occupies more timeline than the source it is drawn from, so several timeline ticks map
    // to a single source tick and a playhead strictly inside the clip can still land on a
    // source offset of zero. Refused rather than applied: either half would carry no source at
    // all, which is a clip that cannot be decoded, trimmed or rendered.
    if (offset <= Duration::zero() || offset >= (original.sourceOut - original.sourceIn)) {
        return err(failedPrecondition(
            "SplitClipCommand: at speed " + std::to_string(original.speed) +
            " the playhead maps to no interior source position; nothing to split"));
    }

    // Fix the right half's id on the first apply so redo reproduces it exactly.
    if (!rightId_) {
        rightId_ = Uuid::generateV4();
    }

    // Left half: keeps id, timelineStart, transitionIn, effects; ends at split.
    Clip left = original;
    left.sourceOut = original.sourceIn + offset;

    // Right half: fresh id, starts at the playhead, carries the remainder; an
    // interior cut is contiguous so it has no incoming transition.
    // Starts where the left half actually ENDS, not at the playhead. The left half's length
    // comes from its source span rescaled by speed, and the round trip timeline -> source ->
    // timeline can move by a tick, so at any speed but 1.0 the playhead is not necessarily the
    // instant the left half stops. Deriving the start from the left half makes the two meet
    // exactly whatever the rounding did. At unit speed this IS the playhead, so nothing about
    // the existing behaviour changes.
    Clip right = original;
    right.id = *rightId_;
    right.sourceIn = original.sourceIn + offset;
    right.sourceOut = original.sourceOut;
    right.timelineStart = left.timelineEnd();
    right.transitionIn = std::nullopt;

    // Capture for revert, then replace the original with the two halves.
    trackId_ = track->id;
    index_ = loc->index;
    original_ = original;

    const Clip previous = track->clips[loc->index];
    track->clips[loc->index] = left;
    track->clips.insert(track->clips.begin() + static_cast<std::ptrdiff_t>(loc->index) + 1, right);

    // The halves meet each other exactly, but their COMBINED length can still differ from the
    // original clip's by a tick, because each end was rounded independently. The clip after
    // them is entitled not to be run into, so the same guarantee MoveClipCommand gives applies
    // here: either the track is left valid, or the edit does not happen at all.
    if (!trackOrderedAndNonOverlapping(*track)) {
        track->clips.erase(track->clips.begin() + static_cast<std::ptrdiff_t>(loc->index) + 1);
        track->clips[loc->index] = previous;
        original_.reset();
        return err(failedPrecondition(
            "SplitClipCommand: the halves would not fit where the clip was; nothing to split"));
    }
    return ok();
}

Result<void> SplitClipCommand::revert(Project& project) {
    if (!original_) {
        return err(failedPrecondition("SplitClipCommand: revert before a successful apply"));
    }
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("SplitClipCommand: track " + idLabel(trackId_) + " not found"));
    }
    if (index_ + 1 >= track->clips.size()) {
        return err(failedPrecondition("SplitClipCommand: split halves are no longer present"));
    }
    auto first = track->clips.begin() + static_cast<std::ptrdiff_t>(index_);
    track->clips.erase(first, first + 2);
    track->clips.insert(track->clips.begin() + static_cast<std::ptrdiff_t>(index_), *original_);
    return ok();
}

// ===========================================================================
// ReorderClipsCommand
// ===========================================================================

ReorderClipsCommand::ReorderClipsCommand(Uuid trackId, std::vector<ClipId> newOrder)
    : trackId_(trackId), newOrder_(std::move(newOrder)) {}

Result<void> ReorderClipsCommand::apply(Project& project) {
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("ReorderClipsCommand: track " + idLabel(trackId_) + " not found"));
    }

    // newOrder must be a permutation of the track's current clip ids.
    if (newOrder_.size() != track->clips.size()) {
        return err(invalidArgument(
            "ReorderClipsCommand: new order size does not match the track's clip count"));
    }
    std::unordered_map<ClipId, std::size_t> present;
    present.reserve(track->clips.size());
    for (const Clip& clip : track->clips) {
        ++present[clip.id];
    }
    for (const ClipId& id : newOrder_) {
        auto it = present.find(id);
        if (it == present.end() || it->second == 0) {
            return err(invalidArgument(
                "ReorderClipsCommand: new order is not a permutation of the track's clips"));
        }
        --it->second;
    }

    priorClips_ = track->clips;  // capture for an exact revert
    captured_ = true;

    // Base position: the earliest current clip start, so the reordered block
    // occupies the same starting point on the timeline.
    Duration base = Duration::zero();
    if (!track->clips.empty()) {
        base = track->clips.front().timelineStart;
        for (const Clip& clip : track->clips) {
            if (clip.timelineStart < base) {
                base = clip.timelineStart;
            }
        }
    }

    // Rebuild in the requested order, repacking contiguously (each clip begins
    // where the previous one ends) so the result stays ordered and non-overlapping
    // while preserving the clip count (Requirement 2.7).
    std::vector<Clip> reordered;
    reordered.reserve(newOrder_.size());
    Duration cursor = base;
    for (const ClipId& id : newOrder_) {
        auto it = std::find_if(priorClips_.begin(), priorClips_.end(),
                               [&](const Clip& c) { return c.id == id; });
        Clip clip = *it;
        clip.timelineStart = cursor;
        cursor += clip.duration();
        reordered.push_back(std::move(clip));
    }
    track->clips = std::move(reordered);
    return ok();
}

Result<void> ReorderClipsCommand::revert(Project& project) {
    if (!captured_) {
        return err(failedPrecondition("ReorderClipsCommand: revert before a successful apply"));
    }
    Track* track = findTrack(project, trackId_);
    if (track == nullptr) {
        return err(notFound("ReorderClipsCommand: track " + idLabel(trackId_) + " not found"));
    }
    track->clips = priorClips_;
    return ok();
}

}  // namespace palmier
