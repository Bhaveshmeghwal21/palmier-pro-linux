// SPDX-License-Identifier: GPL-3.0-or-later

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "core/Clip.hpp"
#include "core/Duration.hpp"
#include "core/FrameRate.hpp"
#include "core/Project.hpp"
#include "core/Resolution.hpp"
#include "core/Uuid.hpp"
#include "media/MediaInfo.hpp"
#include "services/Json.hpp"
#include "services/MediaImportService.hpp"
#include "services/ProjectSession.hpp"
#include "services/ToolRegistry.hpp"

namespace palmier::services {
namespace {

Json pathArgs(const std::filesystem::path& path) {
    Json args = Json::object();
    args.set("path", path.string());
    return args;
}

Json kindArgs(std::string kind) {
    Json args = Json::object();
    args.set("kind", std::move(kind));
    return args;
}

Json invokeOk(const ToolRegistry& registry, std::string_view tool, const Json& args) {
    Result<Json> result = registry.invoke(tool, args);
    EXPECT_TRUE(result.isOk()) << tool << ": " << result.error().toString();
    return result.isOk() ? result.value() : Json::object();
}

class MediaRelinkToolsTest : public ::testing::Test {
protected:
    void SetUp() override { std::filesystem::create_directories(dir_); }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    std::filesystem::path writeFile(const char* name) const {
        const auto path = dir_ / name;
        std::ofstream(path, std::ios::binary) << "synthetic media";
        return path;
    }

    static media::MediaInfo probe(const std::filesystem::path&) {
        media::MediaInfo info;
        info.containerFormat = "mov,mp4,m4a,3gp,3g2,mj2";
        info.duration = Duration::fromMilliseconds(2500);
        media::MediaStreamInfo video;
        video.index = 0;
        video.type = media::MediaStreamType::Video;
        video.codecName = "h264";
        video.resolution = Resolution{1920, 1080};
        video.frameRate = FrameRate::fps30();
        info.streams.push_back(video);
        media::MediaStreamInfo audio;
        audio.index = 1;
        audio.type = media::MediaStreamType::Audio;
        audio.codecName = "aac";
        audio.sampleRate = 48000;
        audio.channels = 2;
        info.streams.push_back(audio);
        return info;
    }

    const ToolRegistry& registry() const { return registry_; }

    const std::filesystem::path dir_ = std::filesystem::temp_directory_path() /
                                       ("palmier-relink-" + Uuid::generateV4().toString());
    ProjectSession session_;
    MediaImportService service_{session_, probe};
    ToolRegistry registry_ = buildDefaultToolRegistry(
        session_,
        ToolRegistryHooks{
            .importMedia =
                [this](const std::filesystem::path& path) { return service_.import(path); },
            .relinkMedia =
                [this](const Uuid& assetId, const std::filesystem::path& path) {
                    return service_.relink(assetId, path);
                }});
};

TEST_F(MediaRelinkToolsTest, RelinkPreservesSharedClipReferencesThroughUndoRedoAndSave) {
    const auto original = writeFile("original.mp4");
    const auto replacement = dir_ / "moved.mp4";
    const auto document = dir_ / "relinked.palmier";
    const Json imported = invokeOk(registry(), "media.import", pathArgs(original));
    const std::string id = imported.stringOr("assetId");
    const auto assetId = Uuid::parse(id);
    ASSERT_TRUE(assetId.has_value());

    std::vector<ClipId> clips;
    for (const char* kind : {"video", "audio"}) {
        const Json track = invokeOk(registry(), "timeline.add_track", kindArgs(kind));
        Json placement = Json::object();
        placement.set("trackId", track.stringOr("trackId"));
        placement.set("assetId", id);
        placement.set("sourcePath", imported.stringOr("sourcePath"));
        placement.set("sourceInNs", std::int64_t{250'000'000});
        placement.set("sourceOutNs", std::int64_t{1'000'000'000});
        const Json placed = invokeOk(registry(), "timeline.add_clip", placement);
        const auto clipId = Uuid::parse(placed.stringOr("clipId"));
        ASSERT_TRUE(clipId.has_value());
        clips.push_back(*clipId);
    }
    ASSERT_TRUE(session_.mediaLibrary().setAssetTags(*assetId, {"interview"}).isOk());
    ASSERT_TRUE(session_.mediaLibrary()
                    .registerClip(clips.front(), *session_.mediaLibrary().asset(*assetId),
                                  Duration::fromMilliseconds(250), Duration::fromMilliseconds(1000))
                    .isOk());
    std::filesystem::rename(original, replacement);

    const auto expectPath = [&](const std::string& path, bool missing) {
        const Json list = invokeOk(registry(), "media.list", Json::object());
        ASSERT_EQ(list.intOr("count"), 1);
        const Json& entry = list.find("assets")->asArray().front();
        EXPECT_EQ(entry.stringOr("assetId"), id);
        EXPECT_EQ(entry.stringOr("sourcePath"), path);
        ASSERT_NE(entry.find("missing"), nullptr);
        EXPECT_EQ(entry.boolOr("missing"), missing);
        EXPECT_EQ(entry.find("tags")->asArray().front().asString(), "interview");
        const Project snapshot = session_.engine().snapshot();
        ASSERT_EQ(snapshot.assets.size(), 1u);
        EXPECT_EQ(snapshot.assets.front().sourcePath, path);
        for (const ClipId& clipId : clips) {
            const auto clip = session_.engine().clip(clipId);
            ASSERT_TRUE(clip.has_value());
            EXPECT_EQ(clip->assetRef.assetId, *assetId);
            EXPECT_EQ(clip->assetRef.sourcePath, path);
            EXPECT_EQ(clip->timelineStart, Duration::zero());
            EXPECT_EQ(clip->sourceIn, Duration::fromMilliseconds(250));
            EXPECT_EQ(clip->sourceOut, Duration::fromMilliseconds(1000));
        }
        const auto version = session_.mediaLibrary().selectedVersion(clips.front());
        ASSERT_TRUE(version.has_value());
        EXPECT_EQ(version->assetRef.sourcePath, path);
    };

    const std::string originalPath = imported.stringOr("sourcePath");
    const std::string replacementPath = MediaImportService::resolvePath(replacement).string();
    const auto before = session_.engine().undoDepth();
    expectPath(originalPath, true);
    Json args = pathArgs(dir_ / "absent.mp4");
    args.set("assetId", id);
    EXPECT_TRUE(registry().invoke("media.relink", args).isError());
    EXPECT_EQ(session_.engine().undoDepth(), before);
    expectPath(originalPath, true);

    args.set("path", replacement.string());
    const Json relinked = invokeOk(registry(), "media.relink", args);
    EXPECT_EQ(relinked.stringOr("assetId"), id);
    EXPECT_EQ(relinked.stringOr("sourcePath"), replacementPath);
    EXPECT_EQ(relinked.intOr("durationMs"), 2500);
    EXPECT_TRUE(relinked.boolOr("hasVideo"));
    EXPECT_TRUE(relinked.boolOr("hasAudio"));
    EXPECT_EQ(session_.engine().undoDepth(), before + 1);
    expectPath(replacementPath, false);
    const Json duplicate = invokeOk(registry(), "media.import", pathArgs(replacement));
    EXPECT_EQ(duplicate.stringOr("assetId"), id);
    EXPECT_TRUE(duplicate.boolOr("duplicate"));

    invokeOk(registry(), "edit.undo", Json::object());
    expectPath(originalPath, true);
    invokeOk(registry(), "edit.redo", Json::object());
    expectPath(replacementPath, false);

    invokeOk(registry(), "project.save", pathArgs(document));
    invokeOk(registry(), "project.open", pathArgs(document));
    const Project reopened = session_.engine().snapshot();
    ASSERT_EQ(reopened.assets.size(), 1u);
    EXPECT_EQ(reopened.assets.front().assetId, *assetId);
    EXPECT_EQ(reopened.assets.front().sourcePath, replacementPath);
    EXPECT_EQ(reopened.assets.front().tags, (std::vector<std::string>{"interview"}));
    for (const ClipId& clipId : clips) {
        const auto clip = session_.engine().clip(clipId);
        ASSERT_TRUE(clip.has_value());
        EXPECT_EQ(clip->assetRef.sourcePath, replacementPath);
    }
}

}  // namespace
}  // namespace palmier::services
