// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "services/ProjectSession.hpp"
#include "services/ProjectStore.hpp"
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

TEST(AgentEffectAnimation, BatchReadAndSaveRoundTripAnEditableParameterTrack) {
    ProjectSession session;
    Project project = session.engine().snapshot();
    project.version = SchemaVersion{1, 10};
    Track track;
    track.id = Uuid::generateV4();
    const Uuid assetId = Uuid::generateV4();
    project.assets.emplace_back(assetId, "/media/fixture.mp4");
    Clip clip;
    clip.id = Uuid::generateV4();
    clip.assetRef = project.assets.front();
    clip.sourceOut = Duration::fromSeconds(3.0);
    clip.effects.push_back(Effect::brightness(0.25));
    const std::string effectId = clip.effects.front().id.toString();
    track.clips.push_back(clip);
    project.tracks.push_back(std::move(track));
    ASSERT_TRUE(session.engine().reset(std::move(project)).isOk());
    const ToolRegistry registry = buildDefaultToolRegistry(session);
    constexpr auto kTool = "timeline.set_effect_parameter_keyframes";

    const Json first = Json::object(
        {{"timeNs", std::int64_t{0}},
         {"value", 0.125},
         {"interpolation", "bezier"},
         {"bezier", Json::object({{"x1", 0.25}, {"y1", 0.0}, {"x2", 0.75}, {"y2", 1.0}})}});
    const Json last = Json::object(
        {{"timeNs", std::int64_t{2'000'000'000}}, {"value", 0.75}, {"interpolation", "linear"}});
    const Json points = Json::array({first, last});
    Json args = Json::object({{"clipId", clip.id.toString()},
                              {"effectId", effectId},
                              {"parameter", "amount"},
                              {"keyframes", Json::array({last, first, last})}});

    const auto initial = registry.invoke("timeline.read", Json::object());
    ASSERT_TRUE(initial.isOk());
    const Json batch = Json::object({{"expectedRevision", initial.value().intOr("revision")},
                                     {"edits", Json::array({batchEdit(kTool, args)})}});
    const auto applied = registry.invoke("edit.apply_batch", batch);
    ASSERT_TRUE(applied.isOk()) << applied.error().message();
    EXPECT_EQ(applied.value().find("results")->asArray().at(0).intOr("keyframeCount"), 2);

    const auto read = registry.invoke("timeline.read", Json::object());
    ASSERT_TRUE(read.isOk());
    const auto& renderedClip =
        read.value().find("tracks")->asArray().at(0).find("clips")->asArray().at(0);
    const auto& effect = renderedClip.find("effects")->asArray().at(0);
    EXPECT_EQ(effect.find("animatableParameters")->asArray().at(1).asString(), "amount");
    EXPECT_EQ(*effect.find("parameterKeyframes")->find("amount"), points);
    ASSERT_NE(effect.find("parameterKeyframeDomains"), nullptr);
    EXPECT_EQ(effect.find("parameterKeyframeDomains")->stringOr("amount"), "timeline");
    EXPECT_DOUBLE_EQ(effect.find("parameters")->doubleOr("amount"), 0.25);

    const auto snapshot = session.engine().snapshot();
    const std::string document = serializeProject(snapshot);
    const auto loaded = deserializeProject(document);
    ASSERT_TRUE(loaded.isOk()) << loaded.error().message();
    EXPECT_EQ(loaded.value().version, (SchemaVersion{1, 11}));
    EXPECT_EQ(loaded.value().tracks[0].clips[0].effects[0].parameterKeyframes,
              snapshot.tracks[0].clips[0].effects[0].parameterKeyframes);

    args.set("parameter", "unsupported");
    EXPECT_TRUE(registry.invoke(kTool, args).isError());
    EXPECT_EQ(serializeProject(session.engine().snapshot()), document);
    args.set("parameter", "amount");
    args.set("keyframes", Json::array());
    ASSERT_TRUE(registry.invoke(kTool, args).isOk());
    EXPECT_TRUE(
        session.engine().snapshot().tracks[0].clips[0].effects[0].parameterKeyframes.empty());
    EXPECT_TRUE(session.engine().undo().changed());
    EXPECT_EQ(serializeProject(session.engine().snapshot()), document);
    EXPECT_TRUE(session.engine().undo().changed());
    EXPECT_TRUE(
        session.engine().snapshot().tracks[0].clips[0].effects[0].parameterKeyframes.empty());
}

TEST(AgentEffectAnimation, RetainsEachTracksTimeDomainOnSaveAndUndo) {
    ProjectSession session;
    Project project = session.engine().snapshot();
    project.version = SchemaVersion{1, 11};
    project.assets.emplace_back(Uuid::generateV4(), "/media/domain-fixture.mp4");
    Clip clip;
    clip.id = Uuid::generateV4();
    clip.assetRef = project.assets.front();
    clip.sourceIn = Duration::fromSeconds(2.0);
    clip.sourceOut = Duration::fromSeconds(5.0);
    clip.effects.push_back(Effect::brightness(0.25));
    Track track;
    track.id = Uuid::generateV4();
    track.clips.push_back(clip);
    project.tracks.push_back(std::move(track));
    ASSERT_TRUE(session.engine().reset(std::move(project)).isOk());
    const ToolRegistry registry = buildDefaultToolRegistry(session);
    constexpr auto kTool = "timeline.set_effect_parameter_keyframes";
    const Json points =
        Json::array({Json::object({{"timeNs", std::int64_t{2'000'000'000}}, {"value", 0.5}})});
    Json set = Json::object({{"clipId", clip.id.toString()},
                             {"effectId", clip.effects.front().id.toString()},
                             {"parameter", "amount"},
                             {"timeDomain", "source"},
                             {"keyframes", points}});
    auto applied = registry.invoke(kTool, set);
    ASSERT_TRUE(applied.isOk()) << applied.error().message();
    EXPECT_EQ(applied.value().stringOr("timeDomain"), "source");

    set.set("parameter", "mix");
    set.set("timeDomain", "clip");
    ASSERT_TRUE(registry.invoke(kTool, set).isOk());
    const auto document = serializeProject(session.engine().snapshot());
    const auto loaded = deserializeProject(document);
    ASSERT_TRUE(loaded.isOk()) << loaded.error().message();
    EXPECT_EQ(loaded.value().version, (SchemaVersion{1, 12}));
    EXPECT_EQ(serializeProject(loaded.value()), document);
    ASSERT_TRUE(session.engine().reset(loaded.value()).isOk());

    const auto read = [&] {
        const auto result = registry.invoke("timeline.read", Json::object());
        if (result.isError()) {
            ADD_FAILURE() << result.error().message();
            return Json::object();
        }
        return result.value()
            .find("tracks")
            ->asArray()
            .at(0)
            .find("clips")
            ->asArray()
            .at(0)
            .find("effects")
            ->asArray()
            .at(0);
    };
    auto effect = read();
    ASSERT_NE(effect.find("parameterKeyframeDomains"), nullptr);
    EXPECT_EQ(effect.find("parameterKeyframeDomains")->stringOr("amount"), "source");
    EXPECT_EQ(effect.find("parameterKeyframeDomains")->stringOr("mix"), "clip");

    set.set("timeDomain", "relative");
    EXPECT_TRUE(registry.invoke(kTool, set).isError());
    EXPECT_EQ(serializeProject(session.engine().snapshot()), document);
    set.set("timeDomain", "timeline");
    ASSERT_TRUE(registry.invoke(kTool, set).isOk());
    EXPECT_TRUE(session.engine().undo().changed());
    EXPECT_EQ(serializeProject(session.engine().snapshot()), document);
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
