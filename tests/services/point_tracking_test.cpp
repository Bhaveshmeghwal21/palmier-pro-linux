// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/PointTracker.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "core/MediaAssetRef.hpp"
#include "core/Track.hpp"
#include "core/Uuid.hpp"
#include "gpu/Compositor.hpp"
#include "gpu/GpuContext.hpp"
#include "services/Json.hpp"
#include "services/McpToolExecutor.hpp"
#include "services/ProjectSession.hpp"
#include "services/ToolRegistry.hpp"

namespace palmier::services {
namespace {

constexpr std::uint32_t kWidth = 64;
constexpr std::uint32_t kHeight = 48;

gpu::SourceFrame blankFrame(int brightness) {
    const auto luma = static_cast<std::uint8_t>(brightness);
    return gpu::SourceFrame::solid(kWidth, kHeight, {luma, luma, luma, 255});
}

void paintFeature(gpu::SourceFrame& frame, int x, int y, int brightness, int gain = 1) {
    constexpr std::array feature{56,  18, 108, 41, 82,  12, 94, 52, 8, 72, 83,  0, 62,
                                 117, 21, 77,  24, 102, 29, 88, 33, 5, 64, 115, 51};
    std::size_t sample = 0;
    for (int row = y - 2; row <= y + 2; ++row) {
        for (int column = x - 2; column <= x + 2; ++column) {
            const auto luma = static_cast<std::uint8_t>(brightness + gain * feature[sample++]);
            const auto pixel = (static_cast<std::size_t>(row) * kWidth + column) * 4;
            frame.rgba[pixel] = frame.rgba[pixel + 1] = frame.rgba[pixel + 2] = luma;
        }
    }
}

class PointTrackingTool : public ::testing::Test {
protected:
    void SetUp() override {
        Project project = session.engine().snapshot();
        project.canvas = {kWidth, kHeight};
        project.assets.emplace_back(Uuid::generateV4(), "/synthetic-source.mov");
        Track track;
        track.id = Uuid::generateV4();
        track.kind = TrackKind::Video;
        Clip clip;
        clip.id = Uuid::generateV4();
        clip.assetRef = project.assets.front();
        clip.sourceOut = Duration::fromSeconds(1);
        track.clips.push_back(clip);
        project.tracks.push_back(track);
        ASSERT_TRUE(session.engine().reset(project).isOk());

        ToolRegistryHooks hooks;
        hooks.trackPoint = [this](const Project& snapshot, const PointTrackRequest& request) {
            return trackPoint(compositor, snapshot, request);
        };
        registry = buildDefaultToolRegistry(session, std::move(hooks));
    }

    Result<Json> invoke(const Json& args) {
        McpToolExecutor executor(registry, &session);
        return executor.executeTool("timeline.track_point", args, InvocationSource::Mcp);
    }

    gpu::GpuContext context = gpu::GpuContext::softwareFallback();
    gpu::Compositor compositor{context};
    ProjectSession session;
    ToolRegistry registry;
};

TEST_F(PointTrackingTool, FollowsTranslationAtExactPositionsUntilItLosesTheFeature) {
    std::vector<std::int64_t> rendered;
    compositor.setFrameProvider([&rendered](const Clip&, Duration position) {
        rendered.push_back(position.nanoseconds());
        if (position.nanoseconds() == 7) {
            auto frame = blankFrame(30);
            paintFeature(frame, 20, 24, 30);
            return frame;
        }
        if (position.nanoseconds() == 51) {
            auto frame = blankFrame(15);
            paintFeature(frame, 24, 23, 15, 2);
            return frame;
        }
        if (position.nanoseconds() == 82) {
            auto frame = blankFrame(40);
            paintFeature(frame, 29, 20, 40);
            return frame;
        }
        return blankFrame(30);
    });
    const std::uint64_t revision = session.revision();
    const bool modified = session.status().modified;
    const auto args = Json::parse(
        R"({"positionsNs":[7,51,82,140,181],"x":20,"y":24,"patchRadius":2,"searchRadius":6})");
    ASSERT_TRUE(args.isOk());

    const Result<Json> result = invoke(args.value());
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ((std::vector<std::int64_t>{7, 51, 82, 140}), rendered);
    EXPECT_EQ(session.revision(), revision);
    EXPECT_EQ(session.status().modified, modified);
    EXPECT_FALSE(session.engine().canUndo());
    const Json& output = result.value();
    EXPECT_EQ(output.intOr("revision"), static_cast<std::int64_t>(revision));
    EXPECT_EQ(output.intOr("width"), kWidth);
    EXPECT_EQ(output.intOr("height"), kHeight);
    EXPECT_EQ(output.intOr("trackedThroughNs"), 82);
    const Json* samples = output.find("samples");
    ASSERT_NE(samples, nullptr);
    const auto& entries = samples->asArray();
    ASSERT_EQ(entries.size(), 5u);
    constexpr std::array positions{7, 51, 82, 140, 181};
    constexpr std::array x{20, 24, 29};
    constexpr std::array y{24, 23, 20};
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const Json& entry = entries[i];
        EXPECT_EQ(entry.intOr("positionNs"), positions[i]);
        if (i < x.size()) {
            EXPECT_FALSE(entry.boolOr("lost", true));
            EXPECT_GT(entry.doubleOr("confidence", 0.0), 0.8);
            EXPECT_EQ(entry.intOr("x"), x[i]);
            EXPECT_EQ(entry.intOr("y"), y[i]);
        } else {
            EXPECT_TRUE(entry.boolOr("lost", false));
            EXPECT_EQ(entry.doubleOr("confidence", -1.0), 0.0);
            ASSERT_NE(entry.find("x"), nullptr);
            ASSERT_NE(entry.find("y"), nullptr);
            EXPECT_TRUE(entry.find("x")->isNull());
            EXPECT_TRUE(entry.find("y")->isNull());
        }
    }
}

TEST_F(PointTrackingTool, RejectsAnAmbiguousMatch) {
    compositor.setFrameProvider([](const Clip&, Duration position) {
        auto frame = blankFrame(30);
        if (position.isZero()) {
            paintFeature(frame, 23, 24, 30);
        } else {
            paintFeature(frame, 17, 24, 30);
            paintFeature(frame, 29, 24, 30);
        }
        return frame;
    });
    const auto args =
        Json::parse(R"({"positionsNs":[0,1],"x":23,"y":24,"patchRadius":2,"searchRadius":8})");
    ASSERT_TRUE(args.isOk());
    const auto result = invoke(args.value());
    ASSERT_TRUE(result.isOk());
    EXPECT_EQ(result.value().intOr("trackedThroughNs", -1), 0);
    const Json* samples = result.value().find("samples");
    ASSERT_NE(samples, nullptr);
    ASSERT_EQ(samples->asArray().size(), 2u);
    EXPECT_TRUE(samples->asArray()[1].boolOr("lost"));
    EXPECT_EQ(samples->asArray()[1].doubleOr("confidence", -1.0), 0.0);
}

TEST_F(PointTrackingTool, ValidatesBoundsAndOrderingBeforeRendering) {
    compositor.setFrameProvider([](const Clip&, Duration) {
        ADD_FAILURE() << "invalid tracking inputs must fail before rendering";
        return blankFrame(0);
    });
    const auto descending = Json::parse(R"({"positionsNs":[1,0],"x":20,"y":24})");
    const auto repeated = Json::parse(R"({"positionsNs":[1,1],"x":20,"y":24})");
    const auto fractional = Json::parse(R"({"positionsNs":[0,1.5],"x":20,"y":24})");
    const auto edge = Json::parse(R"({"positionsNs":[0,1],"x":1,"y":24,"patchRadius":2})");
    for (const Result<Json>* args : {&descending, &repeated, &fractional, &edge}) {
        ASSERT_TRUE(args->isOk());
        const auto result = invoke(args->value());
        ASSERT_TRUE(result.isError());
        EXPECT_EQ(result.error().code(), ErrorCode::InvalidArgument);
    }
    const auto oversize = Json::parse(R"({"positionsNs":[0,1],"x":20,"y":24,"searchRadius":49})");
    ASSERT_TRUE(oversize.isOk());
    const auto outOfRange = invoke(oversize.value());
    ASSERT_TRUE(outOfRange.isError());
    EXPECT_EQ(outOfRange.error().code(), ErrorCode::OutOfRange);
}

TEST_F(PointTrackingTool, ReportsAnUnusableSeedAndPropagatesRenderErrors) {
    const auto args = Json::parse(R"({"positionsNs":[0,1],"x":20,"y":24})");
    ASSERT_TRUE(args.isOk());
    compositor.setFrameProvider([](const Clip&, Duration) { return blankFrame(40); });
    const auto flat = invoke(args.value());
    ASSERT_TRUE(flat.isError());
    EXPECT_EQ(flat.error().code(), ErrorCode::FailedPrecondition);

    compositor.setFrameProvider([](const Clip&, Duration) -> Result<gpu::SourceFrame> {
        return err<gpu::SourceFrame>(makeError(ErrorCode::Io, "frame failed"));
    });
    const auto failed = invoke(args.value());
    ASSERT_TRUE(failed.isError());
    EXPECT_EQ(failed.error().code(), ErrorCode::Io);
}

}  // namespace
}  // namespace palmier::services
