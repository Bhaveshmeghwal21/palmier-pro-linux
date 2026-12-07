// SPDX-License-Identifier: GPL-3.0-or-later

#include <gtest/gtest.h>

#include "services/ProjectSession.hpp"
#include "services/ToolRegistry.hpp"

namespace palmier::services {
namespace {

class SubtitleImportTools : public ::testing::Test {
protected:
    ProjectSession session;
    ToolRegistry tools = buildDefaultToolRegistry(session);
    Uuid track = Uuid::generateV4();

    void SetUp() override {
        Project project = session.engine().snapshot();
        Track captions;
        captions.id = track;
        captions.kind = TrackKind::Caption;
        project.tracks.push_back(std::move(captions));
        ASSERT_TRUE(session.engine().reset(std::move(project)).isOk());
    }

    Json arguments(const char* format, const char* content) const {
        Json input = Json::object();
        input.set("trackId", track.toString());
        input.set("format", format);
        input.set("content", content);
        return input;
    }
};

TEST_F(SubtitleImportTools, ImportsSrtWithOffsetAsOneUndoableEdit) {
    Json input = arguments("srt", "1\r\n00:00:00,250 --> 00:00:00,750\r\nFirst\r\nline two\r\n"
                                  "\r\n2\r\n00:00:01,000 --> 00:00:02,000\r\nSecond");
    input.set("offsetNs", std::int64_t{2'000'000'000});
    const auto imported = tools.invoke("timeline.import_captions", input);
    ASSERT_TRUE(imported.isOk()) << imported.error().message();
    EXPECT_EQ(imported.value().intOr("count"), 2);
    auto snapshot = session.engine().snapshot();
    const auto& clips = snapshot.tracks.front().clips;
    ASSERT_EQ(clips.size(), 2u);
    EXPECT_EQ(clips.front().timelineStart.nanoseconds(), 2'250'000'000);
    EXPECT_EQ(clips.front().duration().nanoseconds(), 500'000'000);
    EXPECT_EQ(clips.front().captionText, "First\nline two");
    EXPECT_EQ(session.engine().undoDepth(), 1u);
    EXPECT_TRUE(session.engine().undo().changed());
    EXPECT_TRUE(session.engine().snapshot().tracks.front().clips.empty());
}

TEST_F(SubtitleImportTools, ImportsWebVttCueIdentifiersAndTimingSettings) {
    const auto imported =
        tools.invoke("timeline.import_captions",
                     arguments("webvtt", "WEBVTT\n\nNOTE ignored\n\nintro\n00:03.125 --> 00:04.500 "
                                         "align:start\nHello"));
    ASSERT_TRUE(imported.isOk()) << imported.error().message();
    const auto snapshot = session.engine().snapshot();
    const auto& cue = snapshot.tracks.front().clips.front();
    EXPECT_EQ(cue.timelineStart.nanoseconds(), 3'125'000'000);
    EXPECT_EQ(cue.timelineEnd().nanoseconds(), 4'500'000'000);
    EXPECT_EQ(cue.captionText, "Hello");

    const auto timeline = tools.invoke("timeline.read", Json::object());
    ASSERT_TRUE(timeline.isOk());
    const auto& tracks = timeline.value().find("tracks")->asArray();
    const auto& clips = tracks.front().find("clips")->asArray();
    ASSERT_EQ(clips.size(), 1u);
    EXPECT_EQ(clips.front().stringOr("captionText"), "Hello");
}

TEST_F(SubtitleImportTools, KeepsTimedCuesWithStyleAndRegionIdentifiers) {
    const auto imported =
        tools.invoke("timeline.import_captions",
                     arguments("webvtt", "WEBVTT\n\nSTYLE\n::cue { color: red }\n\n"
                                         "STYLE intro\n00:00.000 --> 00:01.000\nFirst\n\n"
                                         "REGION\n00:01.000 --> 00:02.000\nSecond"));
    ASSERT_TRUE(imported.isOk()) << imported.error().message();
    const auto snapshot = session.engine().snapshot();
    const auto& cues = snapshot.tracks.front().clips;
    ASSERT_EQ(cues.size(), 2u);
    EXPECT_EQ(cues[0].captionText, "First");
    EXPECT_EQ(cues[1].captionText, "Second");
}

TEST_F(SubtitleImportTools, RefusesOverlapsAndMalformedTimesWithoutPartialEdits) {
    const char* conflict = "1\n00:00:00,000 --> 00:00:01,000\nOne\n\n"
                           "2\n00:00:00,500 --> 00:00:02,000\nTwo";
    EXPECT_TRUE(tools.invoke("timeline.import_captions", arguments("srt", conflict)).isError());
    const char* malformed = "WEBVTT\n\n00:64.000 --> 00:65.000\nImpossible";
    EXPECT_TRUE(tools.invoke("timeline.import_captions", arguments("webvtt", malformed)).isError());
    EXPECT_EQ(session.engine().undoDepth(), 0u);
    EXPECT_TRUE(session.engine().snapshot().tracks.front().clips.empty());
}

}  // namespace
}  // namespace palmier::services
