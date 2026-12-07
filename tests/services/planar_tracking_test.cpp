// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/PlanarTracker.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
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

constexpr std::uint32_t kWidth = 96;
constexpr std::uint32_t kHeight = 80;
constexpr std::array<PointPixel, 4> kCorners{{{20, 20}, {68, 20}, {68, 60}, {20, 60}}};

PlanarPoint projected(PointPixel pixel) {
    const double x = pixel.x - 44.0;
    const double y = pixel.y - 40.0;
    const double w = 1.0 - 0.004 * x + 0.008 * y;
    return {50.0 + (0.98 * x + 0.05 * y) / w, 42.0 + (0.05 * x + 0.90 * y) / w};
}

void paintAnchor(gpu::SourceFrame& frame, PointPixel center, std::uint32_t index,
                 bool highContrast = false) {
    std::uint32_t state = (index + 1) * 15273;
    for (auto y = center.y - 2; y <= center.y + 2; ++y) {
        for (auto x = center.x - 2; x <= center.x + 2; ++x) {
            state = state * 1664525u + 1013904223u;
            const auto level =
                static_cast<std::uint8_t>(highContrast ? (state >> 31) * 255 : 70 + (state >> 25));
            const auto at = (static_cast<std::size_t>(y) * kWidth + x) * 4;
            frame.rgba[at] = frame.rgba[at + 1] = frame.rgba[at + 2] = level;
        }
    }
}

gpu::SourceFrame makeFrame(Duration position) {
    auto frame = gpu::SourceFrame::solid(kWidth, kHeight, {32, 32, 32, 255});
    if (position.nanoseconds() >= 190) return frame;
    for (std::uint32_t index = 0; index < 9; ++index) {
        // The stronger static background crosses the original seed boundary.
        if (index != 4) {
            paintAnchor(frame, {20 + 24 * (index % 3), 20 + 20 * (index / 3)}, index + 9, true);
        }
    }
    for (std::uint32_t index = 0; index < 9; ++index) {
        const PointPixel seed{26 + 18 * (index % 3), 25 + 15 * (index / 3)};
        if (position.nanoseconds() == 11) {
            paintAnchor(frame, seed, index);
        } else if (position.nanoseconds() == 52) {
            paintAnchor(frame, {seed.x + 4, seed.y + 2}, index);
        } else if (index != 0) {
            const auto point = projected(seed);
            // One anchor is occluded and a second has a convincing match off the plane.
            const auto offset = index == 4 ? 8 : 0;
            paintAnchor(frame, {std::llround(point.x) + offset, std::llround(point.y)}, index);
        }
    }
    return frame;
}

class PlanarTrackingTool : public ::testing::Test {
protected:
    void SetUp() override {
        Project project = session.engine().snapshot();
        project.canvas = {kWidth, kHeight};
        project.assets.emplace_back(Uuid::generateV4(), "/synthetic-plane.mov");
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
        hooks.trackPlanar = [this](const Project& snapshot, const PlanarTrackRequest& request) {
            return trackPlanar(compositor, snapshot, request);
        };
        registry = buildDefaultToolRegistry(session, std::move(hooks));
    }

    Result<Json> invoke(std::string_view arguments) {
        const auto args = Json::parse(arguments);
        if (args.isError()) return err<Json>(args.error());
        McpToolExecutor executor(registry, &session);
        return executor.executeTool("timeline.track_planar", args.value(), InvocationSource::Mcp);
    }

    gpu::GpuContext context = gpu::GpuContext::softwareFallback();
    gpu::Compositor compositor{context};
    ProjectSession session;
    ToolRegistry registry;
};

TEST_F(PlanarTrackingTool, EstimatesPerspectiveThroughAnOcclusionAndRejectsAnOutlier) {
    std::vector<std::int64_t> rendered;
    compositor.setFrameProvider([&](const Clip&, Duration position) {
        rendered.push_back(position.nanoseconds());
        return makeFrame(position);
    });

    const auto revision = session.revision();
    const bool modified = session.status().modified;
    const auto tracked = invoke(R"({"positionsNs":[11,52,112,190,221],"corners":[
        {"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60},{"x":20,"y":60}],
        "patchRadius":2,"searchRadius":16})");
    ASSERT_TRUE(tracked.isOk()) << tracked.error().toString();
    EXPECT_EQ((std::vector<std::int64_t>{11, 52, 112, 190}), rendered);
    EXPECT_EQ(session.revision(), revision);
    EXPECT_EQ(session.status().modified, modified);
    EXPECT_FALSE(session.engine().canUndo());

    const auto& result = tracked.value();
    EXPECT_EQ(result.intOr("revision"), static_cast<std::int64_t>(revision));
    EXPECT_EQ(result.intOr("width"), kWidth);
    EXPECT_EQ(result.intOr("height"), kHeight);
    EXPECT_EQ(result.intOr("trackedThroughNs"), 112);
    const Json* samples = result.find("samples");
    ASSERT_NE(samples, nullptr);
    ASSERT_EQ(samples->asArray().size(), 5u);
    constexpr std::array positions{11, 52, 112, 190, 221};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const Json& sample = samples->asArray()[i];
        EXPECT_EQ(sample.intOr("positionNs"), positions[i]);
        const Json* corners = sample.find("corners");
        ASSERT_NE(corners, nullptr);
        if (i >= 3) {
            EXPECT_TRUE(sample.boolOr("lost"));
            EXPECT_TRUE(corners->isNull());
            EXPECT_EQ(sample.doubleOr("confidence", -1.0), 0.0);
            continue;
        }
        EXPECT_FALSE(sample.boolOr("lost", true));
        EXPECT_GT(sample.doubleOr("confidence"), 0.5);
        ASSERT_EQ(corners->asArray().size(), kCorners.size());
        for (std::size_t j = 0; j < kCorners.size(); ++j) {
            const auto [x, y] = kCorners[j];
            const auto expected = i == 2 ? projected({x, y})
                                         : PlanarPoint{static_cast<double>(x + (i == 1 ? 4 : 0)),
                                                       static_cast<double>(y + (i == 1 ? 2 : 0))};
            EXPECT_NEAR(corners->asArray()[j].doubleOr("x"), expected.x, 2.0);
            EXPECT_NEAR(corners->asArray()[j].doubleOr("y"), expected.y, 2.0);
        }
    }
}

TEST_F(PlanarTrackingTool, ValidatesCornerShapeOrderAndBoundsBeforeRendering) {
    compositor.setFrameProvider([](const Clip&, Duration position) {
        ADD_FAILURE() << "invalid planar inputs must fail before rendering";
        return makeFrame(position);
    });
    constexpr std::array arguments{
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":68,"y":60},{"x":68,"y":20},{"x":20,"y":60}]})",
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":20},{"x":20,"y":60}]})",
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":96,"y":20},{"x":68,"y":60},{"x":20,"y":60}]})",
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60},{"x":20,"y":60.5}]})",
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60},{"x":20,"y":60,"z":1}]})",
        R"({"positionsNs":[0,1],"corners":[{"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60}]})",
        R"({"positionsNs":[1,0],"corners":[{"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60},{"x":20,"y":60}]})",
    };
    for (const auto* args : arguments) {
        const auto result = invoke(args);
        EXPECT_TRUE(result.isError()) << args;
    }
}

TEST_F(PlanarTrackingTool, ReportsATexturelessSeedAndPropagatesRenderErrors) {
    constexpr auto args = R"({"positionsNs":[0,1],"corners":[
        {"x":20,"y":20},{"x":68,"y":20},{"x":68,"y":60},{"x":20,"y":60}]})";
    compositor.setFrameProvider([](const Clip&, Duration) {
        return gpu::SourceFrame::solid(kWidth, kHeight, {32, 32, 32, 255});
    });
    const auto flat = invoke(args);
    ASSERT_TRUE(flat.isError());
    EXPECT_EQ(flat.error().code(), ErrorCode::FailedPrecondition);

    compositor.setFrameProvider([](const Clip&, Duration) -> Result<gpu::SourceFrame> {
        return err<gpu::SourceFrame>(makeError(ErrorCode::Io, "frame failed"));
    });
    const auto failed = invoke(args);
    ASSERT_TRUE(failed.isError());
    EXPECT_EQ(failed.error().code(), ErrorCode::Io);
}

}  // namespace
}  // namespace palmier::services
