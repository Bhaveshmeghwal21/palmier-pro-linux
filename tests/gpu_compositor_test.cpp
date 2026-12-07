// SPDX-License-Identifier: GPL-3.0-or-later
//
// tests/gpu_compositor_test.cpp — unit tests for the compositing render graph
// (task 7.3, Requirements 10.2 and 10.7).
//
// The Compositor's compositing math is the vendor-neutral, host-memory software
// reference (the same path property P5 validates the GPU against), so these
// tests exercise the real logic directly with no Vulkan loader or GPU: they
// verify visible-clip gathering, z-ordering (painter's order), opacity-weighted
// alpha compositing, the per-clip effect hook, the cleared-canvas base case, and
// the documented error paths. Source frames are supplied through an injected
// ClipFrameProvider (the seam the future MediaDecoder fills).

#include <map>
#include <utility>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "core/Duration.hpp"
#include "core/Effect.hpp"
#include "core/ToneCurve.hpp"
#include "core/Project.hpp"
#include "core/Result.hpp"
#include "core/Uuid.hpp"
#include "gpu/Compositor.hpp"
#include "gpu/GpuContext.hpp"

namespace palmier::gpu {
namespace {

// --- Fixture helpers --------------------------------------------------------

/// A clip covering the whole timeline region [0, 10s), with the given opacity
/// and effects. The asset ref is left nil — the compositor does not validate the
/// project (that is ProjectValidation's job); it only reads geometry/opacity.
Clip makeClip(double opacity = 1.0, std::vector<Effect> effects = {}) {
    Clip c;
    c.id = Uuid::generateV4();
    c.timelineStart = Duration::zero();
    c.sourceIn = Duration::zero();
    c.sourceOut = Duration::fromSeconds(10.0);
    c.opacity = opacity;
    c.effects = std::move(effects);
    return c;
}

Track makeVideoTrack(std::vector<Clip> clips, bool muted = false) {
    Track t;
    t.id = Uuid::generateV4();
    t.kind = TrackKind::Video;
    t.muted = muted;
    t.clips = std::move(clips);
    return t;
}

Track makeAudioTrack(std::vector<Clip> clips) {
    Track t;
    t.id = Uuid::generateV4();
    t.kind = TrackKind::Audio;
    t.clips = std::move(clips);
    return t;
}

Project makeProject(std::vector<Track> tracks) {
    Project p;
    p.id = Uuid::generateV4();
    p.name = "test";
    p.timelineFps = FrameRate::fps30();
    p.canvas = Resolution::hd1080();
    p.tracks = std::move(tracks);
    return p;
}

/// A provider that returns a solid-color frame of `w`x`h` for every clip.
ClipFrameProvider solidProvider(std::uint32_t w, std::uint32_t h, RgbaColor color) {
    return [w, h, color](const Clip&, Duration) -> Result<SourceFrame> {
        return SourceFrame::solid(w, h, color);
    };
}

/// Read the RGBA of the first pixel of a rendered frame.
RgbaColor firstPixel(const RenderedFrame& frame) {
    const auto* px = static_cast<const std::uint8_t*>(frame.hostData());
    return RgbaColor{px[0], px[1], px[2], px[3]};
}

constexpr Duration kAt = Duration::fromSeconds(1.0); // inside [0, 10s)

// --- Visible-clip gathering & z-order --------------------------------------

TEST(CompositorGather, PicksCoveringVideoClipsWithTrackIndexAsZ) {
    Project p = makeProject({
        makeVideoTrack({makeClip()}), // z = 0
        makeVideoTrack({makeClip()}), // z = 1
    });

    auto layers = Compositor::gatherVisibleClips(p, kAt);
    ASSERT_EQ(layers.size(), 2u);
    EXPECT_EQ(layers[0].z, 0u);
    EXPECT_EQ(layers[1].z, 1u);
    EXPECT_LT(layers[0].z, layers[1].z); // ascending (bottom track first)
}

TEST(CompositorGather, SkipsMutedAndAudioTracksAndNonCoveringClips) {
    // A clip that does NOT cover kAt (starts at 5s).
    Clip late = makeClip();
    late.timelineStart = Duration::fromSeconds(5.0);

    Project p = makeProject({
        makeVideoTrack({makeClip()}),          // z=0: covers -> included
        makeVideoTrack({makeClip()}, /*muted=*/true), // z=1: muted -> skipped
        makeAudioTrack({makeClip()}),          // z=2: audio -> skipped
        makeVideoTrack({late}),                // z=3: not covering kAt -> skipped
    });

    auto layers = Compositor::gatherVisibleClips(p, kAt);
    ASSERT_EQ(layers.size(), 1u);
    EXPECT_EQ(layers[0].z, 0u);
}

TEST(CompositorGather, EmptyWhenNoClipCoversPosition) {
    Project p = makeProject({makeVideoTrack({makeClip()})});
    // 20s is past the clip's [0,10s) span.
    auto layers = Compositor::gatherVisibleClips(p, Duration::fromSeconds(20.0));
    EXPECT_TRUE(layers.empty());
}

// --- Painter's order --------------------------------------------------------

TEST(CompositorRender, TopOpaqueLayerOccludesLowerLayers) {
    // Bottom track red, top track green, both fully opaque.
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    const RgbaColor red{255, 0, 0, 255};
    const RgbaColor green{0, 255, 0, 255};

    Project p = makeProject({
        makeVideoTrack({makeClip()}), // z=0 bottom
        makeVideoTrack({makeClip()}), // z=1 top
    });

    // Provider returns green for track-1 clips and red for track-0 clips by
    // alternating on call order is fragile; instead colorize by z via a counter.
    // Simpler: give every clip green EXCEPT flag the bottom red using opacity of
    // frames — here we distinguish by returning red first (bottom drawn first).
    int call = 0;
    comp.setFrameProvider([&](const Clip&, Duration) -> Result<SourceFrame> {
        // gatherVisibleClips sorts ascending by z, and renderAt calls the
        // provider in that order: first the bottom (red), then the top (green).
        return SourceFrame::solid(4, 4, call++ == 0 ? red : green);
    });

    RenderTarget target(4, 4, RgbaColor::opaqueBlack());
    auto rf = comp.renderAt(p, kAt, target);
    ASSERT_TRUE(rf.isOk());
    EXPECT_EQ(rf.value().layerCount(), 2u);
    // Top opaque green fully occludes the bottom red.
    EXPECT_EQ(firstPixel(rf.value()), green);
}

TEST(CompositorRender, AnimatesEffectMixAtTheRequestedTimelinePosition) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    const RgbaColor source{20, 60, 100, 255};
    compositor.setFrameProvider(solidProvider(4, 4, source));
    Effect inversion = Effect::invertColors();
    inversion.parameters["mix"] = 0.25;
    inversion.parameterKeyframes["mix"].points = {
        {Duration::fromSeconds(1.0), 0.0},
        {Duration::fromSeconds(2.0), 1.0, Interpolation::Hold},
        {Duration::fromSeconds(3.0), 0.0},
    };
    const Project project = makeProject({makeVideoTrack({makeClip(1.0, {inversion})})});
    const RenderTarget target(4, 4);

    const auto before = compositor.renderAt(project, Duration::fromSeconds(0.5), target);
    ASSERT_TRUE(before.isOk());
    EXPECT_EQ(firstPixel(before.value()), source);
    const auto midway = compositor.renderAt(project, Duration::fromSeconds(1.5), target);
    ASSERT_TRUE(midway.isOk());
    EXPECT_EQ(firstPixel(midway.value()), (RgbaColor{128, 128, 128, 255}));
    const auto held = compositor.renderAt(project, Duration::fromSeconds(2.5), target);
    ASSERT_TRUE(held.isOk());
    EXPECT_EQ(firstPixel(held.value()), (RgbaColor{235, 195, 155, 255}));
    const auto afterward = compositor.renderAt(project, Duration::fromSeconds(3.5), target);
    ASSERT_TRUE(afterward.isOk());
    EXPECT_EQ(firstPixel(afterward.value()), source);
    EXPECT_DOUBLE_EQ(project.tracks[0].clips[0].effects[0].parameters.at("mix"), 0.25);
}

TEST(CompositorRender, AttachedEffectAnimationUsesTheClipOrSourceClockAfterMoving) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    const RgbaColor source{20, 60, 100, 255};
    const RgbaColor inverted{235, 195, 155, 255};
    compositor.setFrameProvider(solidProvider(4, 4, source));
    const RenderTarget target(4, 4);
    const auto sec = [](double time) { return Duration::fromSeconds(time); };
    Project project = makeProject({makeVideoTrack({makeClip(1.0, {Effect::invertColors()})})});
    Clip& clip = project.tracks.front().clips.front();
    clip.sourceIn = sec(2);
    clip.speed = 2.0;
    auto& animation = clip.effects.front().parameterKeyframes["mix"];
    animation.points = {{sec(0), 0.0, Interpolation::Hold}, {sec(4), 1.0}};
    const auto expectPixel = [&](double time, RgbaColor expected) {
        const auto frame = compositor.renderAt(project, sec(time), target);
        ASSERT_TRUE(frame.isOk());
        EXPECT_EQ(firstPixel(frame.value()), expected) << "at " << time << " seconds";
    };

    animation.timeDomain = KeyframeTimeDomain::Source;
    clip.timelineStart = sec(4);
    expectPixel(4.75, source);    // at source time 3.5
    expectPixel(5.25, inverted);  // at source time 4.5
    clip.timelineStart = sec(10);
    expectPixel(10.75, source);
    expectPixel(11.25, inverted);
    clip.timelineStart = sec(11);
    clip.sourceIn = sec(4);  // same source and timeline pair in the shortened clip
    expectPixel(11.25, inverted);

    animation.timeDomain = KeyframeTimeDomain::Clip;
    animation.points.back().time = sec(0.5);
    expectPixel(11.25, source);
    expectPixel(11.75, inverted);
    clip.timelineStart = sec(16);
    expectPixel(16.25, source);
    expectPixel(16.75, inverted);
}

TEST(CompositorRender, ClipBlendModesCombineSourceAndBackdropChannels) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    const Clip backdrop = makeClip();
    Clip source = makeClip();
    compositor.setFrameProvider([lower = backdrop.id](const Clip& clip, Duration) {
        return SourceFrame::solid(
            1, 1, clip.id == lower ? RgbaColor{64, 128, 192, 255} : RgbaColor{192, 128, 64, 255});
    });
    const std::pair<BlendMode, RgbaColor> cases[] = {
        {BlendMode::Normal, {192, 128, 64, 255}},  {BlendMode::Multiply, {48, 64, 48, 255}},
        {BlendMode::Screen, {208, 192, 208, 255}}, {BlendMode::Overlay, {96, 128, 161, 255}},
        {BlendMode::Add, {255, 255, 255, 255}},    {BlendMode::Difference, {128, 0, 128, 255}},
    };
    for (const auto& [mode, expected] : cases) {
        SCOPED_TRACE(blendModeName(mode));
        source.blendMode = mode;
        const Project project = makeProject({makeVideoTrack({backdrop}), makeVideoTrack({source})});
        const auto frame = compositor.renderAt(project, kAt, RenderTarget{1, 1});
        ASSERT_TRUE(frame.isOk()) << frame.error().toString();
        EXPECT_EQ(firstPixel(frame.value()), expected);
    }
}

TEST(CompositorRender, BlendModeIgnoresHiddenBackdropColorAndHonorsClipOpacity) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    Clip clip = makeClip(0.5);
    clip.blendMode = BlendMode::Multiply;
    const Project project = makeProject({makeVideoTrack({clip})});
    compositor.setFrameProvider(solidProvider(1, 1, RgbaColor{200, 80, 20, 255}));

    const auto frame = compositor.renderAt(project, kAt, RenderTarget{1, 1, {0, 0, 255, 0}});
    ASSERT_TRUE(frame.isOk()) << frame.error().toString();
    EXPECT_EQ(firstPixel(frame.value()), (RgbaColor{100, 40, 10, 128}));
}

// --- Export and Preview agree on every effect this spec adds ---------------
//
// Requirement 8.2 (monitoring-and-grading): assert that export and Preview agree for every
// effect this spec adds, RATHER THAN INFERRING IT from the fact that they share a compositor.
// The inference is currently true and is exactly the kind of thing that stops being true
// quietly -- a preview-only fast path, a resolution-dependent shortcut, or an effect applied
// in the viewer's upload step rather than in the composite would each break it while every
// other test still passed.
//
// So this renders the same project twice through the same seam both paths use --
// Compositor::renderAt -- at the Preview's window size and at an export-sized target, and
// asserts the effect changed the pixels identically. Identical is the right bar because the
// effects are per-pixel colour transforms with no spatial extent: nothing about them may
// depend on how large the frame is.

namespace {

/// Render one effect over a known solid colour at a given size, returning the top-left pixel.
RgbaColor renderEffectAt(const Effect& effect, int width, int height) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    Clip clip = makeClip();
    clip.effects.push_back(effect);
    Project p = makeProject({makeVideoTrack({clip})});

    const RgbaColor source{200, 96, 32, 255};
    comp.setFrameProvider([&](const Clip&, Duration) -> Result<SourceFrame> {
        return SourceFrame::solid(width, height, source);
    });
    auto rf = comp.renderAt(p, kAt, RenderTarget(width, height));
    if (!rf.isOk()) {
        return RgbaColor{0, 0, 0, 0};  // an unrenderable frame fails the assertion below
    }
    return firstPixel(rf.value());
}

}  // namespace

TEST(ExportPreviewAgreement, EveryEffectThisSpecAddsRendersIdenticallyAtPreviewAndExportSizes) {
    // A curve that is emphatically not the identity, and a per-channel primary grade. A LUT is
    // covered separately in gpu_lut_cache_test.cpp, where the table can be injected without a
    // filesystem; here it would only assert that an absent table is a no-op at both sizes.
    std::map<std::string, double> curve;
    curve[curvePointParameterName(CurveChannel::Master, 0, /*isY=*/false)] = 0.0;
    curve[curvePointParameterName(CurveChannel::Master, 0, /*isY=*/true)] = 0.15;
    curve[curvePointParameterName(CurveChannel::Master, 1, /*isY=*/false)] = 1.0;
    curve[curvePointParameterName(CurveChannel::Master, 1, /*isY=*/true)] = 0.8;

    const std::vector<std::pair<const char*, Effect>> cases{
        {"tone curve", Effect{Uuid::generateV4(), EffectType::ToneCurve, curve}},
        {"per-channel grade",
         Effect{Uuid::generateV4(), EffectType::ColorGrade,
                {{"liftR", 0.1}, {"liftG", -0.05}, {"liftB", 0.0},
                 {"gammaR", 1.4}, {"gammaG", 0.8}, {"gammaB", 1.0},
                 {"gainR", 1.1}, {"gainG", 0.9}, {"gainB", 1.0},
                 {"saturation", 0.7}}}},
    };

    for (const auto& [label, effect] : cases) {
        // 640x360 is a plausible Preview window; 1920x1080 is an export frame.
        const RgbaColor preview = renderEffectAt(effect, 640, 360);
        const RgbaColor exported = renderEffectAt(effect, 1920, 1080);

        EXPECT_EQ(preview.r, exported.r) << label << ": red";
        EXPECT_EQ(preview.g, exported.g) << label << ": green";
        EXPECT_EQ(preview.b, exported.b) << label << ": blue";
        EXPECT_EQ(preview.a, exported.a) << label << ": alpha";

        // And the effect must actually have DONE something, or this would pass for an effect
        // the compositor silently ignored at both sizes -- which is the failure it is meant to
        // catch, not a way of passing.
        const RgbaColor untouched = renderEffectAt(
            Effect{Uuid::generateV4(), EffectType::Custom, {}}, 640, 360);
        const bool changedSomething = preview.r != untouched.r || preview.g != untouched.g ||
                                      preview.b != untouched.b;
        EXPECT_TRUE(changedSomething)
            << label << " changed nothing, so this comparison proves nothing";
    }
}

// --- Opacity-weighted alpha compositing ------------------------------------

TEST(CompositorRender, OpacityBlendsTopOverBottom) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    const RgbaColor bottomColor{0, 0, 200, 255}; // opaque blue base
    const RgbaColor topColor{200, 0, 0, 255};    // red, drawn at 50% opacity

    // Bottom fully opaque, top at 0.5 opacity.
    Project p = makeProject({
        makeVideoTrack({makeClip(/*opacity=*/1.0)}), // z=0 bottom
        makeVideoTrack({makeClip(/*opacity=*/0.5)}), // z=1 top
    });

    int call = 0;
    comp.setFrameProvider([&](const Clip&, Duration) -> Result<SourceFrame> {
        return SourceFrame::solid(2, 2, call++ == 0 ? bottomColor : topColor);
    });

    auto rf = comp.renderAt(p, kAt, RenderTarget(2, 2));
    ASSERT_TRUE(rf.isOk());
    const RgbaColor out = firstPixel(rf.value());

    // out = top*0.5 + bottom*0.5  (bottom is fully opaque after being drawn).
    // R: 200*0.5 + 0*0.5   = 100
    // B:   0*0.5 + 200*0.5 = 100
    EXPECT_NEAR(out.r, 100, 1);
    EXPECT_EQ(out.g, 0);
    EXPECT_NEAR(out.b, 100, 1);
    EXPECT_EQ(out.a, 255);
}

// --- Cleared-canvas base case (empty timeline position) --------------------

TEST(CompositorRender, NoVisibleClipsYieldsClearedCanvasWithoutProvider) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx); // no frame provider installed

    Project p = makeProject({makeVideoTrack({makeClip()})});
    const RgbaColor clear{10, 20, 30, 255};

    // Position past all clips: nothing visible, so the provider is never needed.
    auto rf = comp.renderAt(p, Duration::fromSeconds(50.0), RenderTarget(3, 3, clear));
    ASSERT_TRUE(rf.isOk());
    EXPECT_EQ(rf.value().layerCount(), 0u);
    EXPECT_EQ(firstPixel(rf.value()), clear);
}

// --- Per-clip effect hook ---------------------------------------------------

TEST(CompositorRender, AppliesPerClipBrightnessEffect) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    // A single opaque gray clip with a +0.2 brightness effect (~ +51 per channel).
    Clip c = makeClip(1.0, {Effect::brightness(0.2)});
    Project p = makeProject({makeVideoTrack({c})});

    const RgbaColor gray{100, 100, 100, 255};
    comp.setFrameProvider(solidProvider(2, 2, gray));

    auto rf = comp.renderAt(p, kAt, RenderTarget(2, 2, RgbaColor::opaqueBlack()));
    ASSERT_TRUE(rf.isOk());
    const RgbaColor out = firstPixel(rf.value());
    EXPECT_NEAR(out.r, 151, 1); // 100 + 0.2*255
    EXPECT_NEAR(out.g, 151, 1);
    EXPECT_NEAR(out.b, 151, 1);
}

TEST(EffectMix, ZeroBypassesAnEffectAndHalfBlendsTheOriginalAndProcessedColors) {
    Effect effect = Effect::brightness(0.4);
    std::vector<std::uint8_t> pixels{10, 20, 30, 255};
    const auto original = pixels;
    effect.parameters["mix"] = 0.0;
    applyEffectSoftware(effect, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, original);

    effect.parameters["mix"] = 0.5;
    applyEffectSoftware(effect, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{61, 71, 81, 255}));
}

TEST(EffectMix, MixPreservesTheColorOfPartiallyKeyedPixels) {
    const Effect key{Uuid::generateV4(), EffectType::ChromaKey, {{"mix", 0.5}}};
    std::vector<std::uint8_t> pixels{0, 255, 0, 200};
    applyEffectSoftware(key, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{0, 255, 0, 100}));
}

TEST(CornerPin, MapsAnImageToATrapezoidWithTransparentPixelsOutside) {
    std::vector<std::uint8_t> pixels(8 * 8 * 4, 255);
    for (std::size_t y = 0; y < 8; ++y) {
        for (std::size_t x = 0; x < 8; ++x) {
            pixels[(y * 8 + x) * 4] = static_cast<std::uint8_t>(y * 30);
        }
    }
    const Effect pin{
        Uuid::generateV4(), EffectType::CornerPin, {{"topLeftX", 0.25}, {"topRightX", 0.75}}};

    applyEffectSoftware(pin, pixels.data(), 8, 8);

    const auto alpha = [&](std::size_t x, std::size_t y) { return pixels[(y * 8 + x) * 4 + 3]; };
    EXPECT_EQ(alpha(0, 0), 0);
    EXPECT_EQ(alpha(7, 0), 0);
    EXPECT_EQ(alpha(3, 0), 255);
    EXPECT_EQ(alpha(0, 7), 255);
    EXPECT_EQ(alpha(7, 7), 255);
    EXPECT_NEAR(pixels[(4 * 8 + 3) * 4], 158, 1);
}

TEST(CornerPin, DefaultAndCrossedCornersPassThroughTheOriginalPixels) {
    const std::vector<std::uint8_t> original{255, 0, 0, 128, 0, 255, 0, 255};
    std::vector<std::uint8_t> pixels = original;
    Effect pin{Uuid::generateV4(), EffectType::CornerPin};
    applyEffectSoftware(pin, pixels.data(), 2, 1);
    EXPECT_EQ(pixels, original);

    pin.parameters = {{"topLeftX", 1.0}, {"topRightX", 0.0}};
    applyEffectSoftware(pin, pixels.data(), 2, 1);
    EXPECT_EQ(pixels, original);
}

TEST(ChromaKey, RemovesMatchingChromaAcrossBrightnessValues) {
    std::vector<std::uint8_t> pixels{0, 192, 0, 255, 32, 224, 32, 128, 255, 0, 0, 80};
    const Effect key{Uuid::generateV4(),
                     EffectType::ChromaKey,
                     {{"keyG", 192.0 / 255.0}, {"tolerance", 0.0}, {"softness", 0.0}}};

    applyEffectSoftware(key, pixels.data(), 3, 1);

    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{0, 192, 0, 0, 32, 224, 32, 0, 255, 0, 0, 80}));
}

TEST(ChromaKey, SoftnessMultipliesExistingAlphaByMatteCoverage) {
    std::vector<std::uint8_t> pixels{0, 255, 0, 255, 0, 191, 0, 120, 0, 127, 0, 40};
    const Effect key{Uuid::generateV4(),
                     EffectType::ChromaKey,
                     {{"tolerance", 0.0}, {"softness", 64.0 / 255.0}}};

    applyEffectSoftware(key, pixels.data(), 3, 1);

    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{0, 255, 0, 0, 0, 191, 0, 60, 0, 127, 0, 40}));
}

TEST(ChromaKey, DespillTonesDownTheKeyChannelOnSoftEdges) {
    std::vector<std::uint8_t> pixels{0, 191, 0, 120, 255, 0, 0, 255};
    const Effect key{Uuid::generateV4(),
                     EffectType::ChromaKey,
                     {{"tolerance", 0.0}, {"softness", 64.0 / 255.0}, {"spill", 1.0}}};

    applyEffectSoftware(key, pixels.data(), 2, 1);

    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{0, 96, 0, 60, 255, 0, 0, 255}));
}

TEST(ShapeMask, PositionsAHardRectangleAndKeepsTheSourceColors) {
    auto frame = SourceFrame::solid(5, 5, RgbaColor{25, 100, 200, 120});
    const Effect mask{Uuid::generateV4(),
                      EffectType::ShapeMask,
                      {{"centerX", 0.3}, {"centerY", 0.7}, {"width", 0.3}, {"height", 0.3}}};

    applyEffectSoftware(mask, frame.rgba.data(), frame.width, frame.height);

    for (std::size_t y = 0; y < frame.height; ++y) {
        for (std::size_t x = 0; x < frame.width; ++x) {
            const auto* pixel = frame.rgba.data() + (y * frame.width + x) * 4;
            EXPECT_EQ(pixel[0], 25);
            EXPECT_EQ(pixel[1], 100);
            EXPECT_EQ(pixel[2], 200);
            EXPECT_EQ(pixel[3], x == 1 && y == 3 ? 120 : 0) << x << ',' << y;
        }
    }
}

TEST(ShapeMask, FeatherAndInvertMultiplyIncomingAlphaOnTheShapeEdge) {
    const auto original = SourceFrame::solid(5, 3, RgbaColor{25, 100, 200, 120});
    constexpr int expectedAlpha[] = {0, 60, 120, 60, 0};
    constexpr int expectedInvertedAlpha[] = {120, 60, 0, 60, 0};
    for (const double shape : {0.0, 1.0}) {
        SCOPED_TRACE(shape);
        auto frame = original;
        auto inverted = original;
        Effect mask{Uuid::generateV4(),
                    EffectType::ShapeMask,
                    {{"shape", shape}, {"width", 0.4}, {"feather", 2.0 / 3.0}}};
        applyEffectSoftware(mask, frame.rgba.data(), frame.width, frame.height);

        mask.parameters["invert"] = 1.0;
        inverted.rgba[(5 + 4) * 4 + 3] = 0;
        applyEffectSoftware(mask, inverted.rgba.data(), inverted.width, inverted.height);

        for (std::size_t x = 0; x < frame.width; ++x) {
            EXPECT_EQ(frame.rgba[(5 + x) * 4 + 3], expectedAlpha[x]) << x;
            EXPECT_EQ(inverted.rgba[(5 + x) * 4 + 3], expectedInvertedAlpha[x]) << x;
        }
    }
}

TEST(ShapeMask, DefaultIsAnIdentityAndAZeroSizeShapeIsEmpty) {
    const std::vector<std::uint8_t> original{25, 100, 200, 120};
    auto pixels = original;
    Effect mask{Uuid::generateV4(), EffectType::ShapeMask};
    applyEffectSoftware(mask, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, original);

    mask.parameters = {{"shape", 1.0}, {"height", 0.0}, {"feather", 0.5}};
    applyEffectSoftware(mask, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, (std::vector<std::uint8_t>{25, 100, 200, 0}));

    pixels = original;
    mask.parameters["invert"] = 1.0;
    applyEffectSoftware(mask, pixels.data(), 1, 1);
    EXPECT_EQ(pixels, original);
}

TEST(CompositorRender, EllipseMaskRevealsLowerLayerInTheCorners) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    const Effect mask{Uuid::generateV4(), EffectType::ShapeMask, {{"shape", 1.0}}};
    const Clip foreground = makeClip(1.0, {mask});
    const Project project =
        makeProject({makeVideoTrack({makeClip()}), makeVideoTrack({foreground})});
    compositor.setFrameProvider([top = foreground.id](const Clip& clip, Duration) -> SourceFrame {
        const auto color = clip.id == top ? RgbaColor{255, 0, 0, 255} : RgbaColor{0, 0, 255, 255};
        return SourceFrame::solid(5, 3, color);
    });

    const auto frame = compositor.renderAt(project, kAt, RenderTarget{5, 3});
    ASSERT_TRUE(frame.isOk()) << frame.error().toString();
    const auto* pixels = static_cast<const std::uint8_t*>(frame.value().hostData());
    const auto red = [&](std::size_t x, std::size_t y) { return pixels[(y * 5 + x) * 4]; };
    EXPECT_EQ(red(0, 0), 0);
    EXPECT_EQ(pixels[2], 255);
    EXPECT_EQ(red(4, 2), 0);
    EXPECT_EQ(red(0, 1), 255);
    EXPECT_EQ(red(2, 0), 255);
    EXPECT_EQ(red(2, 1), 255);
}

TEST(CompositorRender, ChromaKeyRevealsLowerLayersWithoutAffectingTheForeground) {
    auto context = GpuContext::softwareFallback();
    Compositor compositor(context);
    const Effect key{Uuid::generateV4(), EffectType::ChromaKey};
    const Clip foreground = makeClip(1.0, {key});
    const Project project =
        makeProject({makeVideoTrack({makeClip()}), makeVideoTrack({foreground})});
    compositor.setFrameProvider([top = foreground.id](const Clip& clip, Duration) -> SourceFrame {
        if (clip.id == top) return SourceFrame{2, 1, {0, 255, 0, 255, 255, 0, 0, 255}};
        return SourceFrame::solid(2, 1, RgbaColor{0, 0, 255, 255});
    });

    const auto frame = compositor.renderAt(project, kAt, RenderTarget{2, 1});
    ASSERT_TRUE(frame.isOk()) << frame.error().toString();
    const auto* pixels = static_cast<const std::uint8_t*>(frame.value().hostData());
    const std::vector<std::uint8_t> expected{0, 0, 255, 255, 255, 0, 0, 255};
    EXPECT_EQ((std::vector<std::uint8_t>{pixels, pixels + expected.size()}), expected);
}

TEST(CompositorRender, InjectedSoftwareEffectFnOverridesDefault) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    // Override the effect hook to blank every channel to zero regardless of kind.
    comp.setSoftwareEffectFn([](const Effect&, std::uint8_t* rgba,
                                std::uint32_t w, std::uint32_t h) noexcept {
        const std::size_t n = static_cast<std::size_t>(w) * h * 4u;
        for (std::size_t i = 0; i < n; ++i) rgba[i] = (i % 4 == 3) ? 255 : 0;
    });

    Clip c = makeClip(1.0, {Effect::brightness(0.5)});
    Project p = makeProject({makeVideoTrack({c})});
    comp.setFrameProvider(solidProvider(2, 2, RgbaColor{123, 45, 67, 255}));

    auto rf = comp.renderAt(p, kAt, RenderTarget(2, 2, RgbaColor::opaqueBlack()));
    ASSERT_TRUE(rf.isOk());
    EXPECT_EQ(firstPixel(rf.value()), (RgbaColor{0, 0, 0, 255}));
}

// --- Effect registration ----------------------------------------------------

TEST(CompositorRegister, RegisterEffectTracksKernels) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);

    EXPECT_FALSE(comp.isEffectRegistered(EffectType::Blur));
    EXPECT_EQ(comp.registeredEffectCount(), 0u);

    SpirvModule mod;
    mod.code = {0x07230203u, 0x0u}; // non-empty stand-in bytecode
    comp.registerEffect(EffectType::Blur, mod);

    EXPECT_TRUE(comp.isEffectRegistered(EffectType::Blur));
    EXPECT_EQ(comp.registeredEffectCount(), 1u);

    // Re-registering the same id replaces rather than duplicates.
    comp.registerEffect(EffectType::Blur, mod);
    EXPECT_EQ(comp.registeredEffectCount(), 1u);
}

// --- Error paths ------------------------------------------------------------

TEST(CompositorRender, RejectsDegenerateTarget) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);
    Project p = makeProject({makeVideoTrack({makeClip()})});

    auto rf = comp.renderAt(p, kAt, RenderTarget(0, 0));
    ASSERT_TRUE(rf.isError());
    EXPECT_EQ(rf.error().code(), ErrorCode::InvalidArgument);
}

TEST(CompositorRender, RejectsNonRgba8Target) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);
    Project p = makeProject({makeVideoTrack({makeClip()})});

    RenderTarget target(4, 4);
    target.format = FrameFormat::RGBA16F;
    auto rf = comp.renderAt(p, kAt, target);
    ASSERT_TRUE(rf.isError());
    EXPECT_EQ(rf.error().code(), ErrorCode::Unsupported);
}

TEST(CompositorRender, FailsWhenVisibleClipsButNoProvider) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx); // no provider
    Project p = makeProject({makeVideoTrack({makeClip()})});

    auto rf = comp.renderAt(p, kAt, RenderTarget(4, 4));
    ASSERT_TRUE(rf.isError());
    EXPECT_EQ(rf.error().code(), ErrorCode::FailedPrecondition);
}

TEST(CompositorRender, PropagatesProviderErrorWithoutLeakingFrames) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);
    Project p = makeProject({makeVideoTrack({makeClip()})});

    comp.setFrameProvider([](const Clip&, Duration) -> Result<SourceFrame> {
        return err<SourceFrame>(makeError(ErrorCode::Io, "decode failed"));
    });

    auto rf = comp.renderAt(p, kAt, RenderTarget(4, 4));
    ASSERT_TRUE(rf.isError());
    EXPECT_EQ(rf.error().code(), ErrorCode::Io);

    // The acquired output frame must have been returned to the pool (no leak).
    EXPECT_EQ(ctx.framePool().stats().inUseBytes, 0u);
    EXPECT_EQ(ctx.framePool().stats().framesInUse, 0u);
}

TEST(CompositorRender, RenderedFrameHoldsFrameUntilDestroyed) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);
    Project p = makeProject({makeVideoTrack({makeClip()})});
    comp.setFrameProvider(solidProvider(4, 4, RgbaColor{1, 2, 3, 255}));

    {
        auto rf = comp.renderAt(p, kAt, RenderTarget(4, 4));
        ASSERT_TRUE(rf.isOk());
        EXPECT_GT(ctx.framePool().stats().inUseBytes, 0u); // lease held by RenderedFrame
    }
    // RenderedFrame destroyed -> frame returned to the pool.
    EXPECT_EQ(ctx.framePool().stats().inUseBytes, 0u);
}

// --- Captions (usable-editor task 13; Requirement 10.3's burn-in mode) -----

Track makeCaptionTrack(std::vector<Clip> clips, bool muted = false) {
    Track t;
    t.id = Uuid::generateV4();
    t.kind = TrackKind::Caption;
    t.muted = muted;
    t.clips = std::move(clips);
    return t;
}

/// A caption cue covering [0, 10s), mirroring makeClip's own geometry.
Clip makeCaptionCue(std::string text = "Hello") {
    Clip c;
    c.id = Uuid::generateV4();
    c.timelineStart = Duration::zero();
    c.sourceIn = Duration::zero();
    c.sourceOut = Duration::fromSeconds(10.0);
    c.captionText = std::move(text);
    return c;
}

TEST(CompositorGather, GatherVisibleCaptionCuesPicksCoveringCuesWithTrackIndexAsZ) {
    Project p = makeProject({
        makeVideoTrack({makeClip()}),           // z=0: video, not a caption
        makeCaptionTrack({makeCaptionCue()}),   // z=1: covers -> included
    });

    auto layers = Compositor::gatherVisibleCaptionCues(p, kAt);
    ASSERT_EQ(layers.size(), 1u);
    EXPECT_EQ(layers[0].z, 1u);
    EXPECT_TRUE(layers[0].clip->isCaptionCue());
}

TEST(CompositorGather, GatherVisibleCaptionCuesSkipsMutedTracksAndNonCoveringCues) {
    Clip late = makeCaptionCue();
    late.timelineStart = Duration::fromSeconds(5.0);

    Project p = makeProject({
        makeCaptionTrack({makeCaptionCue()}),         // z=0: covers -> included
        makeCaptionTrack({makeCaptionCue()}, true),   // z=1: muted -> skipped
        makeCaptionTrack({late}),                     // z=2: not covering kAt -> skipped
    });

    auto layers = Compositor::gatherVisibleCaptionCues(p, kAt);
    ASSERT_EQ(layers.size(), 1u);
    EXPECT_EQ(layers[0].z, 0u);
}

TEST(CompositorGather, GatherVisibleCaptionCuesEmptyWhenNoCueCoversPosition) {
    Project p = makeProject({makeCaptionTrack({makeCaptionCue()})});
    auto layers = Compositor::gatherVisibleCaptionCues(p, Duration::fromSeconds(20.0));
    EXPECT_TRUE(layers.empty());
}

TEST(CompositorRender, RendersACaptionCueThroughTheTextRasterizerSeam) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx);
    Project p = makeProject({makeCaptionTrack({makeCaptionCue("Burn me in")})});

    // A fake rasterizer that returns a distinctive color and records the
    // TextStyle it was asked to render — proving renderAt synthesized a style
    // from captionText rather than requiring one already on the clip.
    TextStyle observedStyle;
    bool rasterizerCalled = false;
    comp.setTextRasterizer(
        [&](const TextStyle& style, std::uint32_t w, std::uint32_t h) -> Result<SourceFrame> {
            observedStyle = style;
            rasterizerCalled = true;
            return SourceFrame::solid(w, h, RgbaColor{9, 9, 9, 255});
        });

    RenderTarget target(4, 4, RgbaColor::opaqueBlack());
    auto rf = comp.renderAt(p, kAt, target);
    ASSERT_TRUE(rf.isOk());
    EXPECT_TRUE(rasterizerCalled);
    EXPECT_EQ(observedStyle.content, "Burn me in");
    const RgbaColor expected{9, 9, 9, 255};
    EXPECT_EQ(firstPixel(rf.value()), expected);
}

TEST(CompositorRender, FailsWhenVisibleCaptionCueButNoTextRasterizer) {
    auto ctx = GpuContext::softwareFallback();
    Compositor comp(ctx); // no rasterizer installed
    Project p = makeProject({makeCaptionTrack({makeCaptionCue()})});

    auto rf = comp.renderAt(p, kAt, RenderTarget(4, 4));
    ASSERT_TRUE(rf.isError());
    EXPECT_EQ(rf.error().code(), ErrorCode::FailedPrecondition);
}

} // namespace
} // namespace palmier::gpu
