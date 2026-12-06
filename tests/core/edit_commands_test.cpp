// SPDX-License-Identifier: GPL-3.0-or-later
//
// Unit tests for the clip-level editing commands -- add, delete, move, trim, split,
// reorder, and the ripple operations that shift their neighbours.
//
// Split out of one 2086-line file; the track, project-settings and validation cases are
// in edit_commands_track_test.cpp and the effect, tone-curve, text and caption cases in
// edit_commands_effect_text_test.cpp. All three compile into the same target, so every
// test keeps the name CTest already knew it by.
//
// _Requirements: 2.2, 2.3, 2.4, 2.5, 2.6, 2.7, 3.3, 3.8, 3.10_

#include "core/EditCommands.hpp"

#include <gtest/gtest.h>

#include "edit_commands_test_support.hpp"

namespace palmier {
namespace {

using namespace palmier::testsupport::editcommands;  // NOLINT(google-build-using-namespace)

TEST(AddClipCommand, InsertsInTimelineStartOrder) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));

    const ClipId late = Uuid::generateV4();
    const ClipId early = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(late, ms(2000), ms(0), ms(500))))
                    .changed());
    // Inserting an earlier clip must land before the later one.
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(early, ms(0), ms(0), ms(500))))
                    .changed());

    const Project snap = engine.snapshot();
    ASSERT_EQ(snap.tracks[0].clips.size(), 2u);
    EXPECT_EQ(snap.tracks[0].clips[0].id, early);
    EXPECT_EQ(snap.tracks[0].clips[1].id, late);
}

TEST(AddClipCommand, OverlappingAddIsRejectedByEngine) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(Uuid::generateV4(), ms(0), ms(0), ms(1000))))
                    .changed());

    // Second clip overlaps [0,1000) with no transition -> rejected + rolled back.
    const auto result = engine.apply(std::make_unique<AddClipCommand>(
        trackId, makeClip(Uuid::generateV4(), ms(500), ms(0), ms(1000))));
    EXPECT_TRUE(result.isError());
    EXPECT_EQ(engine.snapshot().tracks[0].clips.size(), 1u);
}

TEST(AddClipCommand, UndoRemovesAndRedoRestores) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    const ClipId id = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(id, ms(0), ms(0), ms(1000))))
                    .changed());

    ASSERT_TRUE(engine.undo().changed());
    EXPECT_FALSE(engine.clip(id).has_value());
    ASSERT_TRUE(engine.redo().changed());
    EXPECT_TRUE(engine.clip(id).has_value());
}

// The asset table is what a saved document carries and what validateProject
// resolves a clip's assetRef against, so placing a clip must register its asset
// there — otherwise a project saved after an import cannot be re-opened. Undo
// removes the entry the add created; redo puts it back.
TEST(AddClipCommand, RegistersTheClipsAssetAndUndoRemovesIt) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    project.timelineFps = FrameRate::fps30();
    project.canvas = Resolution(1920, 1080);
    TimelineEngine engine(std::move(project));

    const ClipId id = Uuid::generateV4();
    const Clip   clip = makeClip(id, ms(0), ms(0), ms(1000));
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(trackId, clip)).changed());

    Project snap = engine.snapshot();
    ASSERT_EQ(snap.assets.size(), 1u);
    EXPECT_EQ(snap.assets[0].assetId, clip.assetRef.assetId);
    EXPECT_EQ(snap.assets[0].sourcePath, clip.assetRef.sourcePath);
    // The clip's assetRef now resolves, which is what makes the project loadable.
    EXPECT_TRUE(validateProject(snap).isOk()) << validateProject(snap).error().toString();

    ASSERT_TRUE(engine.undo().changed());
    EXPECT_TRUE(engine.snapshot().assets.empty());

    ASSERT_TRUE(engine.redo().changed());
    snap = engine.snapshot();
    ASSERT_EQ(snap.assets.size(), 1u);
    EXPECT_EQ(snap.assets[0].assetId, clip.assetRef.assetId);
}

// Resolution is by assetId, so an asset the table already carries — whether from a
// previous add or from the loaded document — gets no second entry, and undoing the
// later add must not remove the entry it did not create.
TEST(AddClipCommand, DoesNotDuplicateAnAlreadyRegisteredAsset) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const MediaAssetRef shared(Uuid::generateV4(), "mem://shared");
    TimelineEngine engine(std::move(project));

    Clip first = makeClip(Uuid::generateV4(), ms(0), ms(0), ms(500));
    first.assetRef = shared;
    Clip second = makeClip(Uuid::generateV4(), ms(1000), ms(0), ms(500));
    second.assetRef = shared;

    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(trackId, first)).changed());
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(trackId, second)).changed());
    ASSERT_EQ(engine.snapshot().assets.size(), 1u);

    // Undoing the second add leaves the entry the FIRST add created in place.
    ASSERT_TRUE(engine.undo().changed());
    ASSERT_EQ(engine.snapshot().assets.size(), 1u);
    EXPECT_EQ(engine.snapshot().assets[0].assetId, shared.assetId);

    // Undoing the first removes it.
    ASSERT_TRUE(engine.undo().changed());
    EXPECT_TRUE(engine.snapshot().assets.empty());
}

// A rejected add is atomic down to the asset table: the engine's rollback must
// leave no orphaned asset entry behind.
TEST(AddClipCommand, RejectedAddLeavesTheAssetTableUnchanged) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(Uuid::generateV4(), ms(0), ms(0), ms(1000))))
                    .changed());
    ASSERT_EQ(engine.snapshot().assets.size(), 1u);

    // Overlaps [0,1000) with no transition -> rejected and rolled back.
    const auto overlapping = engine.apply(std::make_unique<AddClipCommand>(
        trackId, makeClip(Uuid::generateV4(), ms(500), ms(0), ms(1000))));
    ASSERT_TRUE(overlapping.isError());
    EXPECT_EQ(engine.snapshot().assets.size(), 1u);

    // An add naming a track that does not exist likewise registers nothing.
    const auto noTrack = engine.apply(std::make_unique<AddClipCommand>(
        Uuid::generateV4(), makeClip(Uuid::generateV4(), ms(5000), ms(0), ms(500))));
    ASSERT_TRUE(noTrack.isError());
    EXPECT_EQ(engine.snapshot().assets.size(), 1u);
}

// The nil identity cannot be catalogued when a document's media library is
// rebuilt, so it is never added to the table; the clip is still placed.
TEST(AddClipCommand, NilAssetRefIsNotRegistered) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));

    Clip clip = makeClip(Uuid::generateV4(), ms(0), ms(0), ms(500));
    clip.assetRef = MediaAssetRef{};
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(trackId, clip)).changed());

    EXPECT_TRUE(engine.snapshot().assets.empty());
    EXPECT_EQ(engine.snapshot().tracks[0].clips.size(), 1u);
}

// --- DeleteClipCommand -----------------------------------------------------

TEST(DeleteClipCommand, RemovesAndRevertReinsertsAtSameIndex) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    const ClipId c = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(500)),
                               makeClip(b, ms(500), ms(0), ms(500)),
                               makeClip(c, ms(1000), ms(0), ms(500))};

    DeleteClipCommand cmd(b);
    ASSERT_TRUE(cmd.apply(project).isOk());
    ASSERT_EQ(project.tracks[0].clips.size(), 2u);
    EXPECT_EQ(project.tracks[0].clips[0].id, a);
    EXPECT_EQ(project.tracks[0].clips[1].id, c);

    ASSERT_TRUE(cmd.revert(project).isOk());
    ASSERT_EQ(project.tracks[0].clips.size(), 3u);
    EXPECT_EQ(project.tracks[0].clips[1].id, b);  // restored at its former index
}

TEST(DeleteClipCommand, MissingClipFails) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    DeleteClipCommand cmd(Uuid::generateV4());
    const auto result = cmd.apply(project);
    EXPECT_TRUE(result.isError());
    EXPECT_EQ(result.error().code(), ErrorCode::NotFound);
}

// --- MoveClipCommand -------------------------------------------------------

TEST(MoveClipCommand, MovesToValidPositionAndReorders) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(a, ms(0), ms(0), ms(500)))).changed());
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(b, ms(500), ms(0), ms(500)))).changed());

    // Move a to 2000ms: it now sorts after b.
    ASSERT_TRUE(engine.apply(std::make_unique<MoveClipCommand>(a, ms(2000))).changed());
    const Project snap = engine.snapshot();
    EXPECT_EQ(snap.tracks[0].clips[0].id, b);
    EXPECT_EQ(snap.tracks[0].clips[1].id, a);
    EXPECT_EQ(snap.tracks[0].clips[1].timelineStart, ms(2000));
}

TEST(MoveClipCommand, OverlappingDropIsRejectedAndPositionRetained) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(a, ms(0), ms(0), ms(1000)))).changed());
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(b, ms(2000), ms(0), ms(500)))).changed());

    // Drop b at 500ms overlaps a's [0,1000) -> rejected, b retained at 2000ms.
    const auto result = engine.apply(std::make_unique<MoveClipCommand>(b, ms(500)));
    EXPECT_TRUE(result.isError());
    EXPECT_EQ(result.error().code(), ErrorCode::FailedPrecondition);
    const auto moved = engine.clip(b);
    ASSERT_TRUE(moved.has_value());
    EXPECT_EQ(moved->timelineStart, ms(2000));
}

TEST(MoveClipCommand, NegativeDestinationRejected) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(1000), ms(0), ms(500))};

    MoveClipCommand cmd(a, Duration::fromMilliseconds(-100));
    const auto result = cmd.apply(project);
    EXPECT_TRUE(result.isError());
    EXPECT_EQ(project.tracks[0].clips[0].timelineStart, ms(1000));  // unchanged
}

TEST(MoveClipCommand, RevertRestoresPriorOrderAndPositions) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(500)),
                               makeClip(b, ms(500), ms(0), ms(500))};

    MoveClipCommand cmd(a, ms(2000));
    ASSERT_TRUE(cmd.apply(project).isOk());
    ASSERT_TRUE(cmd.revert(project).isOk());
    EXPECT_EQ(project.tracks[0].clips[0].id, a);
    EXPECT_EQ(project.tracks[0].clips[0].timelineStart, ms(0));
    EXPECT_EQ(project.tracks[0].clips[1].id, b);
}

TEST(SlipClipCommand, ChangesSourceWindowWithExactUndoAndRedo) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId id = Uuid::generateV4();
    Clip original = makeClip(id, ms(100), ms(200), ms(1800));
    original.speed = 2.0;
    project.tracks.front().clips = {original};
    TimelineEngine engine(std::move(project));

    ASSERT_TRUE(engine.apply(std::make_unique<SlipClipCommand>(id, ms(150), ms(2500))).changed());
    auto clip = engine.clip(id);
    ASSERT_TRUE(clip.has_value());
    EXPECT_EQ(clip->sourceIn, ms(350));
    EXPECT_EQ(clip->sourceOut, ms(1950));
    EXPECT_EQ(clip->timelineStart, ms(100));
    EXPECT_EQ(clip->timelineEnd(), ms(900));

    ASSERT_TRUE(engine.undo().changed());
    EXPECT_EQ(engine.clip(id)->sourceIn, ms(200));
    EXPECT_EQ(engine.clip(id)->sourceOut, ms(1800));
    ASSERT_TRUE(engine.redo().changed());
    EXPECT_EQ(engine.clip(id)->sourceIn, ms(350));
    EXPECT_EQ(engine.clip(id)->sourceOut, ms(1950));
}

TEST(SlipClipCommand, RefusesASourceWindowBeyondEitherHandle) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId id = Uuid::generateV4();
    project.tracks.front().clips = {makeClip(id, ms(0), ms(100), ms(600))};
    TimelineEngine engine(std::move(project));

    EXPECT_TRUE(engine.apply(std::make_unique<SlipClipCommand>(id, ms(-101), ms(1000))).isError());
    EXPECT_TRUE(engine.apply(std::make_unique<SlipClipCommand>(id, ms(401), ms(1000))).isError());
    EXPECT_EQ(engine.clip(id)->sourceIn, ms(100));
    EXPECT_EQ(engine.clip(id)->sourceOut, ms(600));
    EXPECT_FALSE(engine.canUndo());
}

TEST(RollEditCommand, MovesOnlyTheSharedCutAtEachClipsSpeed) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId leftId = Uuid::generateV4();
    const ClipId rightId = Uuid::generateV4();
    Clip left = makeClip(leftId, ms(100), ms(200), ms(2200));
    Clip right = makeClip(rightId, ms(1100), ms(500), ms(1000));
    left.speed = 2.0;
    right.speed = 0.5;
    project.tracks.front().clips = {left, right};
    TimelineEngine engine(std::move(project));

    const auto expectCut = [&](Duration cut, Duration leftOut, Duration rightIn) {
        EXPECT_EQ(engine.clip(leftId)->timelineStart, ms(100));
        EXPECT_EQ(engine.clip(leftId)->timelineEnd(), cut);
        EXPECT_EQ(engine.clip(leftId)->sourceIn, ms(200));
        EXPECT_EQ(engine.clip(leftId)->sourceOut, leftOut);
        EXPECT_EQ(engine.clip(rightId)->timelineStart, cut);
        EXPECT_EQ(engine.clip(rightId)->timelineEnd(), ms(2100));
        EXPECT_EQ(engine.clip(rightId)->sourceIn, rightIn);
        EXPECT_EQ(engine.clip(rightId)->sourceOut, ms(1000));
    };
    ASSERT_TRUE(engine.apply(std::make_unique<RollEditCommand>(leftId, rightId, ms(1300), ms(3000)))
                    .changed());
    expectCut(ms(1300), ms(2600), ms(600));
    ASSERT_TRUE(engine.undo().changed());
    expectCut(ms(1100), ms(2200), ms(500));
    ASSERT_TRUE(engine.redo().changed());
    expectCut(ms(1300), ms(2600), ms(600));
}

TEST(RollEditCommand, RefusesToMoveACutBeyondEitherHandle) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId left = Uuid::generateV4();
    const ClipId right = Uuid::generateV4();
    project.tracks.front().clips = {makeClip(left, ms(0), ms(100), ms(600)),
                                    makeClip(right, ms(500), ms(100), ms(600))};
    TimelineEngine engine(std::move(project));

    EXPECT_TRUE(
        engine.apply(std::make_unique<RollEditCommand>(left, right, ms(399), ms(700))).isError());
    EXPECT_TRUE(
        engine.apply(std::make_unique<RollEditCommand>(left, right, ms(601), ms(700))).isError());
    EXPECT_EQ(engine.clip(left)->timelineEnd(), ms(500));
    EXPECT_EQ(engine.clip(right)->timelineStart, ms(500));
    EXPECT_FALSE(engine.canUndo());
}

TEST(RollEditCommand, RejectsACutThatWouldRoundAwayFromTheRequestedPosition) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId left = Uuid::generateV4();
    const ClipId right = Uuid::generateV4();
    Clip slower = makeClip(right, ms(500), ms(100), ms(350));
    slower.speed = 0.5;
    project.tracks.front().clips = {makeClip(left, ms(0), ms(100), ms(600)), slower};
    TimelineEngine engine(std::move(project));

    const auto boundary = ms(500) + Duration::fromNanoseconds(1);
    EXPECT_TRUE(
        engine.apply(std::make_unique<RollEditCommand>(left, right, boundary, ms(700))).isError());
    EXPECT_EQ(engine.clip(left)->timelineEnd(), ms(500));
    EXPECT_EQ(engine.clip(right)->timelineEnd(), ms(1000));
    EXPECT_FALSE(engine.canUndo());
}

// --- TrimClipCommand -------------------------------------------------------

TEST(TrimClipCommand, TrimEndSetsOutPoint) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(1000))};

    TrimClipCommand cmd(a, TrimClipCommand::Edge::End, ms(600),
                        FrameRate::fps24(), ms(2000));
    ASSERT_TRUE(cmd.apply(project).isOk());
    const Clip& clip = project.tracks[0].clips[0];
    EXPECT_EQ(clip.sourceOut, ms(600));
    EXPECT_EQ(clip.duration(), ms(600));
    EXPECT_EQ(clip.timelineStart, ms(0));  // start edge unchanged
}

TEST(TrimClipCommand, TrimEndClampedToSourceDuration) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(1000))};

    // Request an out-point beyond the source: clamp to sourceDuration (2000ms).
    TrimClipCommand cmd(a, TrimClipCommand::Edge::End, ms(9000),
                        FrameRate::fps24(), ms(2000));
    ASSERT_TRUE(cmd.apply(project).isOk());
    EXPECT_EQ(project.tracks[0].clips[0].sourceOut, ms(2000));
}

TEST(TrimClipCommand, TrimEndClampedToOneFrameMinimum) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(1000))};

    // Request an out-point below sourceIn: clamp so duration is exactly one frame.
    TrimClipCommand cmd(a, TrimClipCommand::Edge::End, Duration::zero(),
                        FrameRate::fps24(), ms(2000));
    ASSERT_TRUE(cmd.apply(project).isOk());
    EXPECT_EQ(project.tracks[0].clips[0].duration(), FrameRate::fps24().frameDuration());
}

TEST(TrimClipCommand, TrimStartShiftsInPointAndTimeline) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(1000), ms(0), ms(1000))};

    // New in-point at 300ms shifts timelineStart by +300ms.
    TrimClipCommand cmd(a, TrimClipCommand::Edge::Start, ms(300),
                        FrameRate::fps24(), ms(2000));
    ASSERT_TRUE(cmd.apply(project).isOk());
    const Clip& clip = project.tracks[0].clips[0];
    EXPECT_EQ(clip.sourceIn, ms(300));
    EXPECT_EQ(clip.timelineStart, ms(1300));
    EXPECT_EQ(clip.duration(), ms(700));

    ASSERT_TRUE(cmd.revert(project).isOk());
    const Clip& restored = project.tracks[0].clips[0];
    EXPECT_EQ(restored.sourceIn, ms(0));
    EXPECT_EQ(restored.timelineStart, ms(1000));
    EXPECT_EQ(restored.sourceOut, ms(1000));
}

// --- SplitClipCommand ------------------------------------------------------

TEST(SplitClipCommand, InteriorSplitProducesTwoContiguousClips) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(1000))};

    SplitClipCommand cmd(a, ms(400));
    ASSERT_TRUE(cmd.apply(project).isOk());

    const auto& clips = project.tracks[0].clips;
    ASSERT_EQ(clips.size(), 2u);
    const Clip& left = clips[0];
    const Clip& right = clips[1];

    EXPECT_EQ(left.id, a);
    EXPECT_EQ(left.timelineStart, ms(0));
    EXPECT_EQ(left.duration(), ms(400));
    // Right half begins exactly where the left ends (contiguous).
    EXPECT_EQ(right.timelineStart, left.timelineEnd());
    EXPECT_EQ(right.timelineStart, ms(400));
    // Combined duration equals the original.
    EXPECT_EQ(left.duration() + right.duration(), ms(1000));
    // Combined source range equals the original.
    EXPECT_EQ(left.sourceIn, ms(0));
    EXPECT_EQ(right.sourceOut, ms(1000));
    EXPECT_EQ(left.sourceOut, right.sourceIn);

    ASSERT_TRUE(cmd.revert(project).isOk());
    ASSERT_EQ(project.tracks[0].clips.size(), 1u);
    EXPECT_EQ(project.tracks[0].clips[0].id, a);
    EXPECT_EQ(project.tracks[0].clips[0].duration(), ms(1000));
}

TEST(SplitClipCommand, PlayheadOutsideClipFailsWithoutMutation) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(1000), ms(0), ms(1000))};  // [1000,2000)

    // At the boundary and outside are both no-splits.
    SplitClipCommand atStart(a, ms(1000));
    EXPECT_TRUE(atStart.apply(project).isError());
    SplitClipCommand before(a, ms(200));
    EXPECT_TRUE(before.apply(project).isError());
    SplitClipCommand after(a, ms(5000));
    EXPECT_TRUE(after.apply(project).isError());

    // The clip is untouched.
    ASSERT_EQ(project.tracks[0].clips.size(), 1u);
    EXPECT_EQ(project.tracks[0].clips[0].id, a);
    EXPECT_EQ(project.tracks[0].clips[0].duration(), ms(1000));
}

// A track may legally carry an overlap: an incoming clip may start before its
// predecessor ends, by up to its own transition region. Splitting the
// predecessor at a playhead that lies PAST the incoming clip's start would leave
// the track unordered by timelineStart, because the right half is inserted
// immediately after the left one. The engine rejects that split and rolls back,
// so the track never becomes unordered; the same split before the incoming
// clip's start is accepted.
TEST(SplitClipCommand, SplitPastAnOverlappingSuccessorIsRejectedAndRolledBack) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    Clip incoming = makeClip(b, ms(400), ms(0), ms(1000));  // starts inside a
    Transition transition;
    transition.id = Uuid::generateV4();
    transition.kind = TransitionKind::Crossfade;
    transition.duration = ms(600);  // exactly the 600 ms overlap it introduces
    incoming.transitionIn = transition;
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(1000)), std::move(incoming)};

    TimelineEngine engine(std::move(project));

    // Playhead at 500 ms is inside clip a but past the successor's start.
    const auto rejected = engine.apply(std::make_unique<SplitClipCommand>(a, ms(500)));
    EXPECT_TRUE(rejected.isError());
    EXPECT_FALSE(rejected.changed());
    {
        const Project snap = engine.snapshot();
        ASSERT_EQ(snap.tracks[0].clips.size(), 2u);
        EXPECT_EQ(snap.tracks[0].clips[0].id, a);
        EXPECT_EQ(snap.tracks[0].clips[0].duration(), ms(1000));
        EXPECT_EQ(snap.tracks[0].clips[1].id, b);
    }
    EXPECT_FALSE(engine.canUndo());

    // The same clip splits cleanly before the successor's start.
    const auto accepted = engine.apply(std::make_unique<SplitClipCommand>(a, ms(300)));
    EXPECT_TRUE(accepted.changed());
    const Project snap = engine.snapshot();
    ASSERT_EQ(snap.tracks[0].clips.size(), 3u);
    EXPECT_EQ(snap.tracks[0].clips[0].duration(), ms(300));
    EXPECT_EQ(snap.tracks[0].clips[1].timelineStart, ms(300));
    EXPECT_EQ(snap.tracks[0].clips[2].id, b);
}

TEST(SplitClipCommand, RedoReproducesSameRightId) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTrack(trackId));
    const ClipId a = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeClip(a, ms(0), ms(0), ms(1000)))).changed());

    auto split = std::make_unique<SplitClipCommand>(a, ms(400));
    SplitClipCommand* raw = split.get();
    ASSERT_TRUE(engine.apply(std::move(split)).changed());
    const auto rightId = raw->rightClipId();
    ASSERT_TRUE(rightId.has_value());

    ASSERT_TRUE(engine.undo().changed());
    EXPECT_FALSE(engine.clip(*rightId).has_value());
    ASSERT_TRUE(engine.redo().changed());
    // The same right-half id reappears after redo (deterministic re-apply).
    EXPECT_TRUE(engine.clip(*rightId).has_value());
}

// --- ReorderClipsCommand ---------------------------------------------------

TEST(ReorderClipsCommand, ReordersAndPreservesCount) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    const ClipId c = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(500)),
                               makeClip(b, ms(500), ms(0), ms(300)),
                               makeClip(c, ms(800), ms(0), ms(200))};

    ReorderClipsCommand cmd(trackId, {c, a, b});
    ASSERT_TRUE(cmd.apply(project).isOk());

    const auto& clips = project.tracks[0].clips;
    ASSERT_EQ(clips.size(), 3u);  // count preserved (Requirement 2.7)
    EXPECT_EQ(clips[0].id, c);
    EXPECT_EQ(clips[1].id, a);
    EXPECT_EQ(clips[2].id, b);
    // Repacked contiguously from the earliest start (0): c(200) a(500) b(300).
    EXPECT_EQ(clips[0].timelineStart, ms(0));
    EXPECT_EQ(clips[1].timelineStart, ms(200));
    EXPECT_EQ(clips[2].timelineStart, ms(700));

    ASSERT_TRUE(cmd.revert(project).isOk());
    const auto& restored = project.tracks[0].clips;
    EXPECT_EQ(restored[0].id, a);
    EXPECT_EQ(restored[1].id, b);
    EXPECT_EQ(restored[2].id, c);
    EXPECT_EQ(restored[1].timelineStart, ms(500));
}

TEST(ReorderClipsCommand, NonPermutationRejected) {
    Uuid trackId;
    Project project = makeProjectWithOneTrack(trackId);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    project.tracks[0].clips = {makeClip(a, ms(0), ms(0), ms(500)),
                               makeClip(b, ms(500), ms(0), ms(500))};

    // Contains an unknown id -> not a permutation.
    ReorderClipsCommand cmd(trackId, {a, Uuid::generateV4()});
    const auto result = cmd.apply(project);
    EXPECT_TRUE(result.isError());
    EXPECT_EQ(result.error().code(), ErrorCode::InvalidArgument);
    // Track unchanged.
    EXPECT_EQ(project.tracks[0].clips[0].id, a);
    EXPECT_EQ(project.tracks[0].clips[1].id, b);
}

// ===========================================================================
// Ripple editing and gap management (usable-editor task 8; Requirement 5)
//
// Each of the three commands is checked for the three things Requirement 5.3 and
// task 8.4 ask of it: the shift is exactly the stated amount, the track still
// satisfies the ordered/non-overlapping invariant afterwards (asserted through the
// engine, which rejects and rolls back any command that breaks it), and the whole
// change reverses in ONE undo. Refusals are checked to leave the project untouched.
// ===========================================================================

// A project with `trackCount` empty video tracks; ids are returned in order.
Project makeProjectWithTracks(std::size_t trackCount, std::vector<Uuid>& trackIdsOut) {
    Project project;
    project.id = Uuid::generateV4();
    project.name = "ripple";
    for (std::size_t i = 0; i < trackCount; ++i) {
        Track track;
        track.id = Uuid::generateV4();
        track.kind = TrackKind::Video;
        trackIdsOut.push_back(track.id);
        project.tracks.push_back(std::move(track));
    }
    return project;
}

// Three one-second clips separated by half-second gaps: 0..1000, 1500..2500,
// 3000..4000. The gaps are what a ripple edit closes.
Project makeRippleProject(Uuid& trackIdOut, ClipId& a, ClipId& b, ClipId& c) {
    std::vector<Uuid> ids;
    Project project = makeProjectWithTracks(1, ids);
    trackIdOut = ids[0];
    a = Uuid::generateV4();
    b = Uuid::generateV4();
    c = Uuid::generateV4();
    project.tracks[0].clips.push_back(makeClip(a, ms(0), ms(0), ms(1000)));
    project.tracks[0].clips.push_back(makeClip(b, ms(1500), ms(0), ms(1000)));
    project.tracks[0].clips.push_back(makeClip(c, ms(3000), ms(0), ms(1000)));
    return project;
}

TEST(RippleDeleteCommand, ShiftsLaterClipsEarlierByTheRemovedDuration) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));

    // Removing the middle clip (one second long) pulls only what followed it.
    ASSERT_TRUE(engine.apply(std::make_unique<RippleDeleteCommand>(b)).changed());

    const Project after = engine.snapshot();
    ASSERT_EQ(after.tracks[0].clips.size(), 2u);
    EXPECT_EQ(after.tracks[0].clips[0].id, a);
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, ms(0));   // before it: unmoved
    EXPECT_EQ(after.tracks[0].clips[1].id, c);
    EXPECT_EQ(after.tracks[0].clips[1].timelineStart, ms(2000));  // 3000 - 1000
    EXPECT_EQ(after.tracks[0].clips[1].duration(), ms(1000));     // duration untouched
    EXPECT_TRUE(checkTimelineInvariants(after).isOk());
}

TEST(RippleDeleteCommand, ReversesInOneUndo) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));
    const Project before = engine.snapshot();

    ASSERT_TRUE(engine.apply(std::make_unique<RippleDeleteCommand>(a)).changed());
    ASSERT_EQ(engine.snapshot().tracks[0].clips.size(), 2u);

    // ONE undo, not one per shifted clip (Requirement 5.3).
    ASSERT_TRUE(engine.undo().changed());
    const Project restored = engine.snapshot();
    ASSERT_EQ(restored.tracks[0].clips.size(), 3u);
    for (std::size_t i = 0; i < restored.tracks[0].clips.size(); ++i) {
        EXPECT_EQ(restored.tracks[0].clips[i].id, before.tracks[0].clips[i].id);
        EXPECT_EQ(restored.tracks[0].clips[i].timelineStart,
                  before.tracks[0].clips[i].timelineStart);
    }
    EXPECT_FALSE(engine.canUndo());  // exactly one entry was recorded
}

TEST(RippleDeleteCommand, AnUnknownClipChangesNothing) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));

    const CommandResult result =
        engine.apply(std::make_unique<RippleDeleteCommand>(Uuid::generateV4()));
    EXPECT_FALSE(result.changed());
    EXPECT_EQ(engine.snapshot().tracks[0].clips.size(), 3u);
    EXPECT_FALSE(engine.canUndo());
}

TEST(RippleTrimCommand, EndEdgeShiftsLaterClipsByTheDurationChange) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));

    // Shorten the first clip from 1000ms to 600ms: a -400ms duration change.
    ASSERT_TRUE(engine.apply(std::make_unique<RippleTrimCommand>(
                                 a, RippleTrimCommand::Edge::End, ms(600),
                                 FrameRate::fps25(), ms(1000)))
                    .changed());

    const Project after = engine.snapshot();
    EXPECT_EQ(after.tracks[0].clips[0].duration(), ms(600));
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, ms(0));      // leading edge fixed
    EXPECT_EQ(after.tracks[0].clips[1].timelineStart, ms(1100));   // 1500 - 400
    EXPECT_EQ(after.tracks[0].clips[2].timelineStart, ms(2600));   // 3000 - 400
    EXPECT_EQ(after.tracks[0].clips[1].duration(), ms(1000));      // followers unretimed
    EXPECT_TRUE(checkTimelineInvariants(after).isOk());

    ASSERT_TRUE(engine.undo().changed());
    const Project restored = engine.snapshot();
    EXPECT_EQ(restored.tracks[0].clips[0].duration(), ms(1000));
    EXPECT_EQ(restored.tracks[0].clips[1].timelineStart, ms(1500));
    EXPECT_EQ(restored.tracks[0].clips[2].timelineStart, ms(3000));
    EXPECT_FALSE(engine.canUndo());
}

TEST(RippleTrimCommand, StartEdgeLeavesTheTrailingEdgeAndLaterClipsWhereTheyWere) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));

    // Move the first clip's in-point 200ms later: its leading edge moves with it,
    // its trailing edge does not, so nothing after it may move.
    ASSERT_TRUE(engine.apply(std::make_unique<RippleTrimCommand>(
                                 a, RippleTrimCommand::Edge::Start, ms(200),
                                 FrameRate::fps25(), ms(1000)))
                    .changed());

    const Project after = engine.snapshot();
    EXPECT_EQ(after.tracks[0].clips[0].sourceIn, ms(200));
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, ms(200));
    EXPECT_EQ(after.tracks[0].clips[0].timelineEnd(), ms(1000));  // unchanged
    EXPECT_EQ(after.tracks[0].clips[1].timelineStart, ms(1500));  // untouched
    EXPECT_EQ(after.tracks[0].clips[2].timelineStart, ms(3000));  // untouched
    EXPECT_TRUE(checkTimelineInvariants(after).isOk());
}

// --- PR 397: multicam ripple-trim synchronisation --------------------------
//
// The backlog entry's own acceptance check, expressed as a test: two clips on
// DIFFERENT tracks in one clipGroup, plus a third ungrouped clip; extending the
// in-point of one grouped clip moves both grouped clips by exactly that duration,
// leaves the ungrouped clip alone, and undoes as one history entry.
TEST(RippleTrimCommand, KeepsGroupedMulticamAnglesSynchronised) {
    std::vector<Uuid> trackIds;
    Project project = makeProjectWithTracks(3, trackIds);

    // Both grouped angles start at the same place with the same source range, and
    // both have source to spare before their in-point so the trim can extend it.
    const ClipId angleOne = Uuid::generateV4();
    const ClipId angleTwo = Uuid::generateV4();
    const ClipId ungrouped = Uuid::generateV4();
    project.tracks[0].clips.push_back(makeClip(angleOne, ms(1000), ms(500), ms(1500)));
    project.tracks[1].clips.push_back(makeClip(angleTwo, ms(1000), ms(500), ms(1500)));
    project.tracks[2].clips.push_back(makeClip(ungrouped, ms(1000), ms(500), ms(1500)));

    ClipGroup group;
    group.id = Uuid::generateV4();
    group.clipIds = {angleOne, angleTwo};
    project.clipGroups.push_back(group);

    TimelineEngine engine(std::move(project));

    // Extend the in-point by 300ms (500 -> 200): each grouped clip's leading edge
    // moves 300ms EARLIER, which is what "moves by exactly that duration" means.
    ASSERT_TRUE(engine.apply(std::make_unique<RippleTrimCommand>(
                                 angleOne, RippleTrimCommand::Edge::Start, ms(200),
                                 FrameRate::fps25(), ms(1500)))
                    .changed());

    const Project after = engine.snapshot();
    EXPECT_EQ(after.tracks[0].clips[0].sourceIn, ms(200));
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, ms(700));  // 1000 - 300
    // The other angle followed by the same amount and stays aligned with the first.
    EXPECT_EQ(after.tracks[1].clips[0].sourceIn, ms(200));
    EXPECT_EQ(after.tracks[1].clips[0].timelineStart, ms(700));
    EXPECT_EQ(after.tracks[1].clips[0].timelineStart, after.tracks[0].clips[0].timelineStart);
    EXPECT_EQ(after.tracks[1].clips[0].duration(), after.tracks[0].clips[0].duration());
    // The ungrouped clip is untouched.
    EXPECT_EQ(after.tracks[2].clips[0].sourceIn, ms(500));
    EXPECT_EQ(after.tracks[2].clips[0].timelineStart, ms(1000));
    EXPECT_TRUE(checkTimelineInvariants(after).isOk());

    // One history entry for the whole cross-track change.
    ASSERT_TRUE(engine.undo().changed());
    const Project restored = engine.snapshot();
    EXPECT_EQ(restored.tracks[0].clips[0].timelineStart, ms(1000));
    EXPECT_EQ(restored.tracks[0].clips[0].sourceIn, ms(500));
    EXPECT_EQ(restored.tracks[1].clips[0].timelineStart, ms(1000));
    EXPECT_EQ(restored.tracks[1].clips[0].sourceIn, ms(500));
    EXPECT_FALSE(engine.canUndo());
}

TEST(RippleTrimCommand, AGroupedAngleThatCannotAbsorbTheTrimRefusesTheWholeEdit) {
    std::vector<Uuid> trackIds;
    Project project = makeProjectWithTracks(2, trackIds);

    // The second angle has no source before its in-point, so extending by 300ms
    // cannot apply to it; the whole command must then change nothing at all.
    const ClipId angleOne = Uuid::generateV4();
    const ClipId angleTwo = Uuid::generateV4();
    project.tracks[0].clips.push_back(makeClip(angleOne, ms(1000), ms(500), ms(1500)));
    project.tracks[1].clips.push_back(makeClip(angleTwo, ms(1000), ms(0), ms(1000)));

    ClipGroup group;
    group.id = Uuid::generateV4();
    group.clipIds = {angleOne, angleTwo};
    project.clipGroups.push_back(group);

    TimelineEngine engine(std::move(project));
    const Project before = engine.snapshot();

    const CommandResult result = engine.apply(std::make_unique<RippleTrimCommand>(
        angleOne, RippleTrimCommand::Edge::Start, ms(200), FrameRate::fps25(), ms(1500)));
    EXPECT_FALSE(result.changed());

    const Project after = engine.snapshot();
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, before.tracks[0].clips[0].timelineStart);
    EXPECT_EQ(after.tracks[0].clips[0].sourceIn, before.tracks[0].clips[0].sourceIn);
    EXPECT_EQ(after.tracks[1].clips[0].timelineStart, before.tracks[1].clips[0].timelineStart);
    EXPECT_EQ(after.tracks[1].clips[0].sourceIn, before.tracks[1].clips[0].sourceIn);
    EXPECT_FALSE(engine.canUndo());
}

TEST(CloseGapCommand, ClosesTheFollowingGapAndLeavesDurationsUnchanged) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));

    // The gap after the first clip is 500ms (it ends at 1000, b starts at 1500).
    ASSERT_TRUE(engine.apply(std::make_unique<CloseGapCommand>(a)).changed());

    const Project after = engine.snapshot();
    EXPECT_EQ(after.tracks[0].clips[0].timelineStart, ms(0));     // the clip itself stays
    EXPECT_EQ(after.tracks[0].clips[1].timelineStart, ms(1000));  // abuts its predecessor
    EXPECT_EQ(after.tracks[0].clips[2].timelineStart, ms(2500));  // 3000 - 500
    for (const Clip& clip : after.tracks[0].clips) {
        EXPECT_EQ(clip.duration(), ms(1000));  // Requirement 5.5: durations unchanged
    }
    EXPECT_TRUE(checkTimelineInvariants(after).isOk());

    ASSERT_TRUE(engine.undo().changed());
    EXPECT_EQ(engine.snapshot().tracks[0].clips[1].timelineStart, ms(1500));
    EXPECT_FALSE(engine.canUndo());
}

TEST(CloseGapCommand, RefusesWhenTheClipIsLastOnItsTrack) {
    Uuid trackId;
    ClipId a, b, c;
    TimelineEngine engine(makeRippleProject(trackId, a, b, c));
    const Project before = engine.snapshot();

    const CommandResult result = engine.apply(std::make_unique<CloseGapCommand>(c));
    EXPECT_FALSE(result.changed());
    const Project after = engine.snapshot();
    for (std::size_t i = 0; i < after.tracks[0].clips.size(); ++i) {
        EXPECT_EQ(after.tracks[0].clips[i].timelineStart,
                  before.tracks[0].clips[i].timelineStart);
    }
    EXPECT_FALSE(engine.canUndo());
}

TEST(CloseGapCommand, RefusesWhenNoGapFollows) {
    std::vector<Uuid> trackIds;
    Project project = makeProjectWithTracks(1, trackIds);
    const ClipId a = Uuid::generateV4();
    const ClipId b = Uuid::generateV4();
    // Abutting clips: the second begins exactly where the first ends.
    project.tracks[0].clips.push_back(makeClip(a, ms(0), ms(0), ms(1000)));
    project.tracks[0].clips.push_back(makeClip(b, ms(1000), ms(0), ms(1000)));
    TimelineEngine engine(std::move(project));

    const CommandResult result = engine.apply(std::make_unique<CloseGapCommand>(a));
    EXPECT_FALSE(result.changed());
    EXPECT_EQ(engine.snapshot().tracks[0].clips[1].timelineStart, ms(1000));
    EXPECT_FALSE(engine.canUndo());
}

// ===========================================================================
// Text and titles (usable-editor task 12; Requirement 9)
// ===========================================================================

// A text clip is placed through the existing AddClipCommand — no new command —
// and, because its assetRef is left at its default (nil, "invalid") value,
// AddClipCommand's own asset-registration step adds nothing to Project.assets,
// exactly the behaviour that lets a text clip carry no source media at all.
TEST(AddClipCommand, PlacesATextClipWithoutRegisteringAnyAsset) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneTextTrack(trackId));

    const ClipId clipId = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeTextClip(clipId, ms(0), ms(2000), "Hello")))
                    .changed());

    const Project snap = engine.snapshot();
    ASSERT_EQ(snap.tracks[0].clips.size(), 1u);
    const Clip& clip = snap.tracks[0].clips[0];
    EXPECT_TRUE(clip.isTextClip());
    EXPECT_EQ(clip.textStyle->content, "Hello");
    EXPECT_FALSE(clip.assetRef.isValid());
    EXPECT_TRUE(snap.assets.empty());
}

// Requirement 9.1's round-trip half at the domain level: a text clip's own
// existing operations — move, trim, split — already work through the identical
// commands every other clip uses, since a text clip is just a Clip whose
// textStyle happens to be set. Moving one is the simplest of the three to prove.
TEST(MoveClipCommand, MovesATextClipThroughTheIdenticalCommandEveryOtherClipUses) {
    Uuid trackId;
    Project project = makeProjectWithOneTextTrack(trackId);
    const ClipId clipId = Uuid::generateV4();
    project.tracks[0].clips.push_back(makeTextClip(clipId, ms(0), ms(1000), "Title"));
    TimelineEngine engine(std::move(project));

    ASSERT_TRUE(engine.apply(std::make_unique<MoveClipCommand>(clipId, ms(5000))).changed());

    const Project snap = engine.snapshot();
    const Clip& moved = snap.tracks[0].clips[0];
    EXPECT_EQ(moved.timelineStart, ms(5000));
    EXPECT_TRUE(moved.isTextClip());
    EXPECT_EQ(moved.textStyle->content, "Title");  // the move touched nothing else
}

// ---------------------------------------------------------------------------
// Captions and transcription (usable-editor task 13; Requirement 10)
// ---------------------------------------------------------------------------

TEST(AddClipCommand, PlacesACaptionCueWithoutRegisteringAnyAsset) {
    Uuid trackId;
    TimelineEngine engine(makeProjectWithOneCaptionTrack(trackId));

    const ClipId clipId = Uuid::generateV4();
    ASSERT_TRUE(engine.apply(std::make_unique<AddClipCommand>(
                                 trackId, makeCaptionCue(clipId, ms(0), ms(2000), "Hello")))
                    .changed());

    const Project snap = engine.snapshot();
    ASSERT_EQ(snap.tracks[0].clips.size(), 1u);
    const Clip& clip = snap.tracks[0].clips[0];
    EXPECT_TRUE(clip.isCaptionCue());
    EXPECT_EQ(*clip.captionText, "Hello");
    EXPECT_FALSE(clip.assetRef.isValid());
    EXPECT_TRUE(snap.assets.empty());
}

// Requirement 10.1's round-trip half at the domain level: a caption cue's own
// existing operations already work through the identical commands every other
// clip uses, since a caption cue is just a Clip whose captionText happens to
// be set. Removing one via DeleteClipCommand is what timeline.remove_caption_cue
// reuses directly.
TEST(DeleteClipCommand, RemovesACaptionCueThroughTheIdenticalCommandEveryOtherClipUses) {
    Uuid trackId;
    Project project = makeProjectWithOneCaptionTrack(trackId);
    const ClipId clipId = Uuid::generateV4();
    project.tracks[0].clips.push_back(makeCaptionCue(clipId, ms(0), ms(1000), "Hello"));
    TimelineEngine engine(std::move(project));

    ASSERT_TRUE(engine.apply(std::make_unique<DeleteClipCommand>(clipId)).changed());
    EXPECT_TRUE(engine.snapshot().tracks[0].clips.empty());

    ASSERT_TRUE(engine.undo().changed());
    ASSERT_EQ(engine.snapshot().tracks[0].clips.size(), 1u);
    EXPECT_EQ(*engine.snapshot().tracks[0].clips[0].captionText, "Hello");
}
}  // namespace
}  // namespace palmier
