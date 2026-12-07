// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "services/ProjectSession.hpp"
#include "services/ToolRegistry.hpp"

namespace palmier::services {
namespace {

Json batchEdit(const std::string& tool, Json arguments) {
    Json edit = Json::object();
    edit.set("name", tool);
    edit.set("arguments", std::move(arguments));
    return edit;
}

TEST(AgentTimelineRead, LimitsClipsToARequestedRangeWithoutChangingCoordinates) {
    Uuid trackId, assetId;
    ProjectSession session;
    Project project = session.engine().snapshot();
    Track track;
    track.id = trackId = Uuid::generateV4();
    assetId = Uuid::generateV4();
    project.tracks.push_back(track);
    project.assets.emplace_back(assetId, "/media/fixture.mp4");
    ASSERT_TRUE(session.engine().reset(std::move(project)).isOk());
    const ToolRegistry registry = buildDefaultToolRegistry(session);
    Json clip = Json::object();
    clip.set("trackId", trackId.toString());
    clip.set("assetId", assetId.toString());
    clip.set("sourceOutNs", std::int64_t{1'000'000'000});
    ASSERT_TRUE(registry.invoke("timeline.add_clip", clip).isOk());
    clip.set("timelineStartNs", std::int64_t{1'000'000'000});
    clip.set("sourceOutNs", std::int64_t{2'000'000'000});
    const auto second = registry.invoke("timeline.add_clip", clip);
    ASSERT_TRUE(second.isOk());

    Json args = Json::object();
    args.set("rangeStartNs", std::int64_t{1'000'000'000});
    args.set("rangeEndNs", std::int64_t{1'500'000'000});
    const auto read = registry.invoke("timeline.read", args);
    ASSERT_TRUE(read.isOk());
    const auto& output = read.value();
    const auto& clips = output.find("tracks")->asArray().at(0).find("clips")->asArray();
    ASSERT_EQ(clips.size(), 1u);
    EXPECT_EQ(clips[0].stringOr("id"), second.value().stringOr("clipId"));
    EXPECT_EQ(clips[0].intOr("timelineStartNs"), 1'000'000'000);
    EXPECT_EQ(clips[0].intOr("durationNs"), 2'000'000'000);
    EXPECT_EQ(output.intOr("durationNs"), 3'000'000'000);
}

TEST(AgentEditBatch, CommitsOnceAndOneUndoRevertsAllEdits) {
    ProjectSession session;
    const ToolRegistry registry = buildDefaultToolRegistry(session);
    const Result<Json> before = registry.invoke("timeline.read", Json::object());
    ASSERT_TRUE(before.isOk());
    ASSERT_NE(before.value().find("revision"), nullptr);
    Json track = Json::object();
    track.set("kind", "video");
    Json edits = Json::array();
    edits.push_back(batchEdit("timeline.add_track", track));
    edits.push_back(batchEdit("timeline.add_track", track));
    Json request = Json::object();
    request.set("expectedRevision", before.value().intOr("revision"));
    request.set("edits", std::move(edits));
    request.set("requestId", Uuid::generateV4().toString());

    const Result<Json> applied = registry.invoke("edit.apply_batch", request);
    ASSERT_TRUE(applied.isOk());
    EXPECT_EQ(applied.value().intOr("revision"), before.value().intOr("revision") + 1);
    EXPECT_EQ(applied.value().find("results")->asArray().size(), 2u);
    EXPECT_EQ(session.engine().snapshot().tracks.size(), 2u);
    EXPECT_EQ(session.engine().undoDepth(), 1u);
    const auto retry = registry.invoke("edit.apply_batch", request);
    ASSERT_TRUE(retry.isOk());
    EXPECT_EQ(retry.value(), applied.value());
    Json reorderedEdit = Json::object();
    reorderedEdit.set("arguments", track);
    reorderedEdit.set("name", "timeline.add_track");
    Json reordered = Json::object();
    reordered.set("requestId", request.stringOr("requestId"));
    reordered.set("edits", Json::array({reorderedEdit, reorderedEdit}));
    reordered.set("expectedRevision", before.value().intOr("revision"));
    const auto reorderedRetry = registry.invoke("edit.apply_batch", reordered);
    ASSERT_TRUE(reorderedRetry.isOk());
    EXPECT_EQ(reorderedRetry.value(), applied.value());
    Json differentTrack = Json::object({{"kind", "audio"}});
    reordered.set("edits",
                  Json::array({reorderedEdit, batchEdit("timeline.add_track", differentTrack)}));
    EXPECT_TRUE(registry.invoke("edit.apply_batch", reordered).isError());
    EXPECT_EQ(session.engine().snapshot().tracks.size(), 2u);
    EXPECT_EQ(session.engine().undoDepth(), 1u);
    EXPECT_TRUE(session.engine().undo().changed());
    EXPECT_TRUE(session.engine().snapshot().tracks.empty());
    EXPECT_TRUE(registry.invoke("edit.apply_batch", request).isError());
    EXPECT_TRUE(session.engine().redo().changed());
    EXPECT_EQ(session.engine().snapshot().tracks.size(), 2u);
}

TEST(AgentEditBatch, InvalidLaterEditPreservesStateAndRedoHistory) {
    ProjectSession session;
    const ToolRegistry registry = buildDefaultToolRegistry(session);
    Json track = Json::object();
    track.set("kind", "video");
    ASSERT_TRUE(registry.invoke("timeline.add_track", track).isOk());
    ASSERT_TRUE(session.engine().undo().changed());
    const auto revision = static_cast<std::int64_t>(session.revision());

    Json remove = Json::object();
    remove.set("trackId", Uuid::generateV4().toString());
    Json edits = Json::array();
    edits.push_back(batchEdit("timeline.add_track", track));
    edits.push_back(batchEdit("timeline.remove_track", remove));
    Json request = Json::object();
    request.set("expectedRevision", revision);
    request.set("edits", std::move(edits));

    const Result<Json> failed = registry.invoke("edit.apply_batch", request);
    ASSERT_TRUE(failed.isError());
    EXPECT_NE(failed.error().message().find("edit 2"), std::string::npos);
    EXPECT_EQ(static_cast<std::int64_t>(session.revision()), revision);
    EXPECT_TRUE(session.engine().snapshot().tracks.empty());
    EXPECT_EQ(session.engine().undoDepth(), 0u);
    EXPECT_EQ(session.engine().redoDepth(), 1u);
}

}  // namespace
}  // namespace palmier::services
