// SPDX-License-Identifier: GPL-3.0-or-later
//
// gpu/EffectKernels.cpp — GLSL compute sources for the built-in effect kernels,
// their shaderc-based SPIR-V compilation, and the registry that installs them on
// a Compositor (design.md "Effects as SPIR-V compute kernels"; Requirements 10.2
// and 10.7, task 7.4).
//
// Each GLSL kernel below mirrors the matching branch of applyEffectSoftware in
// Compositor.cpp: rgba8 images are sampled/stored in normalized [0,1] space, so
// e.g. brightness adds `amount` (== amount*255 / 255), contrast scales about
// 128/255, color grade applies gain then lift then a luma-mix saturation, blur
// averages the same edge-clamped (2r+1)^2 window, and crop clears pixels outside
// the same rounded normalized rect. That keeps the GPU output within property
// P5's per-channel tolerance of the software reference.
//
// Compilation uses shaderc (a real project dependency). The whole file builds
// without shaderc too: shadercAvailable() reports false and the compile entry
// points return an Unsupported error, so the compositor simply keeps using the
// software effect path (the guard pattern shared with the rest of the GPU layer).

#include "gpu/EffectKernels.hpp"

#include <utility>

#include "core/Error.hpp"

#if defined(PALMIER_HAVE_SHADERC)
#include <shaderc/shaderc.hpp>
#endif

namespace palmier::gpu {
namespace {

// --- GLSL compute sources ---------------------------------------------------
//
// Common layout across kernels: input image at binding 0, output image at the
// last binding, parameters in a push_constant block, one invocation per pixel
// with an out-of-bounds guard. The math is the normalized-space twin of the
// host-memory reference in Compositor.cpp.

constexpr std::string_view kBrightnessSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { float amount; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    // amount*255 in byte space == amount in normalized [0,1] space.
    vec3 rgb = clamp(c.rgb + vec3(pc.amount), 0.0, 1.0);
    imageStore(outImage, p, vec4(rgb, c.a));
}
)glsl";

constexpr std::string_view kContrastSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { float amount; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    const float mid = 128.0 / 255.0;   // match the CPU reference's mid-gray (128)
    vec4 c = imageLoad(inImage, p);
    vec3 rgb = clamp((c.rgb - vec3(mid)) * (1.0 + pc.amount) + vec3(mid), 0.0, 1.0);
    imageStore(outImage, p, vec4(rgb, c.a));
}
)glsl";

constexpr std::string_view kBlurSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { int radius; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    int r = pc.radius;
    if (r <= 0) { imageStore(outImage, p, c); return; }
    int x0 = max(0, p.x - r);
    int x1 = min(size.x - 1, p.x + r);
    int y0 = max(0, p.y - r);
    int y1 = min(size.y - 1, p.y + r);
    vec3 sum = vec3(0.0);
    int count = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            sum += imageLoad(inImage, ivec2(x, y)).rgb;
            count += 1;
        }
    }
    vec3 avg = sum / float(count);
    imageStore(outImage, p, vec4(avg, c.a)); // alpha preserved
}
)glsl";

// Edge-preserving bilateral denoise (upstream parity: the `denoise` tool category).
//
// One term separates this from kBlurSrc above: each neighbour is weighted by a Gaussian of
// its Rec.601 luma distance from the centre pixel, so an edge's neighbours are weighted to
// near zero and survive while noise in a flat region averages out.
//
// `rgba8` images are UNORM, so imageLoad yields [0,1] here and the CPU reference divides by
// 255 to reach the same units. That matters more than it does for blur: the weight is
// NON-LINEAR, so byte-space and normalized-space arithmetic would not agree. The sigma
// scale, the luma coefficients and the exp() are therefore written identically on both
// sides -- see gpu::applyDenoise in Compositor.cpp.
constexpr std::string_view kDenoiseSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { float strength; int radius; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    float strength = clamp(pc.strength, 0.0, 1.0);
    int r = pc.radius;
    // Exact no-op, matching DenoiseValues::isIdentity() on the host.
    if (strength <= 0.0 || r <= 0) { imageStore(outImage, p, c); return; }

    const vec3 kLuma = vec3(0.299, 0.587, 0.114);
    float centreLuma = dot(c.rgb, kLuma);
    float sigma = strength * 0.25;
    float denom = 2.0 * sigma * sigma;

    int x0 = max(0, p.x - r);
    int x1 = min(size.x - 1, p.x + r);
    int y0 = max(0, p.y - r);
    int y1 = min(size.y - 1, p.y + r);

    vec3  sum = vec3(0.0);
    float weightSum = 0.0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            vec3  s = imageLoad(inImage, ivec2(x, y)).rgb;
            float d = dot(s, kLuma) - centreLuma;
            float weight = exp(-(d * d) / denom);
            sum += weight * s;
            weightSum += weight;
        }
    }
    // weightSum >= 1: the centre pixel's own weight is exp(0).
    imageStore(outImage, p, vec4(sum / weightSum, c.a)); // alpha preserved
}
)glsl";

constexpr std::string_view kCropTransformSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params {
    float cropLeft; float cropTop; float cropRight; float cropBottom;
} pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    int x0 = int(clamp(pc.cropLeft,   0.0, 1.0) * float(size.x) + 0.5);
    int x1 = int(clamp(pc.cropRight,  0.0, 1.0) * float(size.x) + 0.5);
    int y0 = int(clamp(pc.cropTop,    0.0, 1.0) * float(size.y) + 0.5);
    int y1 = int(clamp(pc.cropBottom, 0.0, 1.0) * float(size.y) + 0.5);
    bool inside = (p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1);
    vec4 c = imageLoad(inImage, p);
    imageStore(outImage, p, inside ? c : vec4(0.0)); // outside -> transparent black
}
)glsl";

// Lift / gamma / gain primary grade (monitoring-and-grading Requirement 4).
//
// ORDER OF OPERATIONS — gain, then lift, then gamma, then saturation
// (Requirement 4.5). Fixed and stated here because the software reference in
// gpu::applyColorGrade mirrors it line for line and the two must not drift; any
// other order produces a visibly different image from the same nine numbers.
//
// The gamma step is SKIPPED ENTIRELY when all three exponents are 1.0, and that is
// a correctness requirement rather than an optimisation (Requirement 4.2). Gamma is
// meaningless on a negative value — a negative lift can easily produce one, and
// pow() is undefined there — so the step clamps its input up to 0 first. At an
// exponent of 1.0 that clamp would still be observable, because saturation below 1
// mixes toward a luma computed from the UNCLAMPED values: an existing project with
// a negative lift would shift. Guarding the whole step keeps the default path
// bit-for-bit what it was before this kernel gained gamma at all.
//
// Gamma is applied as pow(x, 1/gamma), so a gamma ABOVE 1 brightens midtones, which
// is the direction every colour tool's midtone control moves. The exponent is
// clamped away from zero so a gamma of 0 cannot divide by it.
constexpr std::string_view kColorGradeSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params {
    float gainR;  float gainG;  float gainB;
    float liftR;  float liftG;  float liftB;
    float gammaR; float gammaG; float gammaB;
    float saturation;
} pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    vec3 rgb = c.rgb * vec3(pc.gainR, pc.gainG, pc.gainB)
                     + vec3(pc.liftR, pc.liftG, pc.liftB);
    vec3 gamma = vec3(pc.gammaR, pc.gammaG, pc.gammaB);
    if (gamma != vec3(1.0)) {
        rgb = pow(max(rgb, vec3(0.0)), vec3(1.0) / max(gamma, vec3(1.0 / 1024.0)));
    }
    float luma = dot(rgb, vec3(0.299, 0.587, 0.114)); // Rec.601
    rgb = mix(vec3(luma), rgb, pc.saturation);
    rgb = clamp(rgb, 0.0, 1.0);
    imageStore(outImage, p, vec4(rgb, c.a));
}
)glsl";

// Secondary (qualifier-masked) grade -- upstream parity: the `color` category's secondary
// grading half.
//
// The correction is kColorGradeSrc's, unchanged, so the two must stay identical; the host
// side pins that with a byte-for-byte equivalence test rather than by sharing code.
//
// The qualifier mirrors core::qualifierMask. Three details are load-bearing:
//
//   * `mod()` is used for the hue sector, and the host reference uses a FLOOR-based modulo
//     rather than fmod for exactly that reason -- fmod disagrees for negative operands.
//   * saturation is HSV saturation (delta/max), not HSL saturation.
//   * the mask reads the UNGRADED pixel, so raising a gain cannot widen the selection.
//
// A mask of 1 stores the graded value directly instead of mixing to it, matching the host
// so a fully selected pixel is graded in full rather than to within a rounding step.
constexpr std::string_view kSecondaryGradeSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params {
    float gainR;  float gainG;  float gainB;
    float liftR;  float liftG;  float liftB;
    float gammaR; float gammaG; float gammaB;
    float saturation;
    float hueCenter; float hueWidth;
    float satMin;    float satMax;
    float lumaMin;   float lumaMax;
    float softness;
} pc;

float bandWeight(float v, float lo, float hi, float feather) {
    if (v >= lo && v <= hi) return 1.0;
    float d = v < lo ? lo - v : v - hi;
    if (feather <= 0.0) return 0.0;
    return max(0.0, 1.0 - d / feather);
}

float qualifierMask(vec3 rgb) {
    float softness = clamp(pc.softness, 0.0, 1.0);
    float maxc = max(rgb.r, max(rgb.g, rgb.b));
    float minc = min(rgb.r, min(rgb.g, rgb.b));
    float delta = maxc - minc;

    float hueWeight = 1.0;
    float width = clamp(pc.hueWidth, 0.0, 360.0);
    if (width < 360.0) {
        float hue = 0.0;
        if (delta > 0.0) {
            float sector;
            if (maxc == rgb.r)      sector = (rgb.g - rgb.b) / delta;
            else if (maxc == rgb.g) sector = (rgb.b - rgb.r) / delta + 2.0;
            else                    sector = (rgb.r - rgb.g) / delta + 4.0;
            hue = 60.0 * mod(sector, 6.0);
        }
        float centre = mod(pc.hueCenter, 360.0);
        float distance = abs(hue - centre);
        if (distance > 180.0) distance = 360.0 - distance;
        hueWeight = bandWeight(distance, 0.0, width * 0.5, softness * 60.0);
    }
    if (hueWeight <= 0.0) return 0.0;

    float saturation = maxc <= 0.0 ? 0.0 : delta / maxc;
    float satWeight = bandWeight(saturation, pc.satMin, pc.satMax, softness * 0.5);
    if (satWeight <= 0.0) return 0.0;

    float luma = dot(rgb, vec3(0.299, 0.587, 0.114)); // Rec.601
    float lumaWeight = bandWeight(luma, pc.lumaMin, pc.lumaMax, softness * 0.5);

    return hueWeight * satWeight * lumaWeight;
}

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);

    float mask = qualifierMask(c.rgb);
    if (mask <= 0.0) { imageStore(outImage, p, c); return; }

    vec3 rgb = c.rgb * vec3(pc.gainR, pc.gainG, pc.gainB)
                     + vec3(pc.liftR, pc.liftG, pc.liftB);
    vec3 gamma = vec3(pc.gammaR, pc.gammaG, pc.gammaB);
    if (gamma != vec3(1.0)) {
        rgb = pow(max(rgb, vec3(0.0)), vec3(1.0) / max(gamma, vec3(1.0 / 1024.0)));
    }
    float luma = dot(rgb, vec3(0.299, 0.587, 0.114)); // Rec.601
    rgb = mix(vec3(luma), rgb, pc.saturation);

    vec3 outRgb = mask >= 1.0 ? rgb : mix(c.rgb, rgb, mask);
    imageStore(outImage, p, vec4(clamp(outRgb, 0.0, 1.0), c.a));
}
)glsl";

// Tone curve (monitoring-and-grading Requirement 5).
//
// This kernel does not evaluate a curve. It indexes a 256-entry transfer table, one
// per RGB channel, computed on the host by core::bakeToneCurve and uploaded as a
// 256x3 R8 image at binding 2.
//
// That is the whole design, and it is why criteria 5.3 and 5.4 need no tolerance
// argument: the pipeline is RGBA8, so 256 entries is not an approximation of the
// transfer function but the transfer function itself, and the interpolation between
// control points therefore happens exactly once, on the host, in double precision.
// This kernel and gpu::applyToneCurveSoftware read the SAME bytes and agree exactly
// rather than within 1 LSB.
//
// It also avoids a limit that would otherwise be imposed by the transport rather than
// by the design: push constants are only guaranteed to be 128 bytes, so four channels
// of variable-length control points could not be passed that way at all.
//
// The master curve is already composed into each channel's table (per-channel first,
// then master), which is why there are three tables and no master here.
// ---------------------------------------------------------------------------
// LUT (monitoring-and-grading task 7; Requirement 7.6)
// ---------------------------------------------------------------------------
//
// A `.cube` 3D LUT applied by trilinear interpolation. The table is uploaded as a
// 2D RGBA8 image of size (size*size) x size -- a flattened cube, with red and
// green across and blue down -- because a 3D image would need a sampler binding
// this compositor does not create, and the flattening is arithmetic the kernel
// can do without one.
//
// The interpolation is written out longhand rather than left to a hardware
// sampler for the same reason gpu::CubeLut::sample exists on the host: the two
// must agree within property P5's 1-LSB tolerance, and a sampler's filtering
// precision is an implementation detail that varies by device. Eight explicit
// texel reads and seven mixes are reproducible everywhere.
//
// Clamped, not extrapolated, on both paths: continuing a LUT's edge gradient
// past its 0..1 domain is how a look blows a highlight nobody asked for.
constexpr std::string_view kLutSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(binding = 2, rgba8) uniform readonly  image2D lutTable; // (size*size) x size
layout(push_constant) uniform Params { int size; } pc;

vec3 lutTexel(int r, int g, int b) {
    // The flattening: x = g * size + r, y = b. Getting this wrong transposes the
    // table, which still renders a plausible image -- so the host's
    // CubeLut::at() uses the same order and a test asserts each primary's
    // position rather than only the entry count.
    return imageLoad(lutTable, ivec2(g * pc.size + r, b)).rgb;
}

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 imageSizePx = imageSize(inImage);
    if (p.x >= imageSizePx.x || p.y >= imageSizePx.y) return;
    vec4 c = imageLoad(inImage, p);
    if (pc.size < 2) { imageStore(outImage, p, c); return; }

    float last = float(pc.size - 1);
    vec3 f = clamp(c.rgb, 0.0, 1.0) * last;
    ivec3 i0 = ivec3(floor(f));
    ivec3 i1 = min(i0 + 1, ivec3(pc.size - 1));
    vec3 d = f - vec3(i0);

    vec3 c000 = lutTexel(i0.r, i0.g, i0.b);
    vec3 c100 = lutTexel(i1.r, i0.g, i0.b);
    vec3 c010 = lutTexel(i0.r, i1.g, i0.b);
    vec3 c110 = lutTexel(i1.r, i1.g, i0.b);
    vec3 c001 = lutTexel(i0.r, i0.g, i1.b);
    vec3 c101 = lutTexel(i1.r, i0.g, i1.b);
    vec3 c011 = lutTexel(i0.r, i1.g, i1.b);
    vec3 c111 = lutTexel(i1.r, i1.g, i1.b);

    vec3 c00 = mix(c000, c100, d.r);
    vec3 c10 = mix(c010, c110, d.r);
    vec3 c01 = mix(c001, c101, d.r);
    vec3 c11 = mix(c011, c111, d.r);
    vec3 outRgb = mix(mix(c00, c10, d.g), mix(c01, c11, d.g), d.b);

    imageStore(outImage, p, vec4(outRgb, c.a)); // alpha preserved
}
)glsl";

constexpr std::string_view kToneCurveSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(binding = 2, r8)    uniform readonly  image2D curveTables; // 256 x 3 (R,G,B rows)
layout(push_constant) uniform Params { float reserved; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    // round() rather than a truncating cast: the input byte is recovered exactly, so
    // the lookup index is the byte the host baked the table against. Truncating would
    // read the neighbouring entry for most values and shift the whole image by one.
    ivec3 idx = ivec3(round(c.rgb * 255.0));
    float r = imageLoad(curveTables, ivec2(idx.r, 0)).r;
    float g = imageLoad(curveTables, ivec2(idx.g, 1)).r;
    float b = imageLoad(curveTables, ivec2(idx.b, 2)).r;
    imageStore(outImage, p, vec4(r, g, b, c.a)); // alpha preserved
}
)glsl";

// Invert colors (upstream PR 408; Requirements 14.4): rgb = 1 - rgb, alpha kept.
// In byte space that is exactly 255 - value, which is what the software
// reference computes: 1.0 - n stored back through the rgba8 round-to-nearest
// conversion yields round(255 - value) == 255 - value for every input byte, so
// the two paths agree exactly (well inside property P5's 1-of-255 tolerance).
// The kernel takes no parameters; the push-constant block is a reserved
// placeholder so every kernel keeps the same dispatch signature.
constexpr std::string_view kInvertColorsSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inImage;
layout(binding = 1, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { float reserved; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inImage);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 c = imageLoad(inImage, p);
    // 255 - value in byte space == 1.0 - value in normalized [0,1] space.
    vec3 rgb = clamp(vec3(1.0) - c.rgb, 0.0, 1.0);
    imageStore(outImage, p, vec4(rgb, c.a)); // alpha unchanged
}
)glsl";

constexpr std::string_view kTransitionSrc = R"glsl(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0, rgba8) uniform readonly  image2D inA;
layout(binding = 1, rgba8) uniform readonly  image2D inB;
layout(binding = 2, rgba8) uniform writeonly image2D outImage;
layout(push_constant) uniform Params { float progress; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    ivec2 size = imageSize(inA);
    if (p.x >= size.x || p.y >= size.y) return;
    vec4 a = imageLoad(inA, p);
    vec4 b = imageLoad(inB, p);
    vec4 o = mix(a, b, clamp(pc.progress, 0.0, 1.0)); // cross-dissolve, alpha too
    imageStore(outImage, p, o);
}
)glsl";

}  // namespace

std::string_view effectKernelName(EffectKernel kernel) noexcept {
    switch (kernel) {
        case EffectKernel::Brightness:
            return "brightness";
        case EffectKernel::Contrast:
            return "contrast";
        case EffectKernel::Blur:
            return "blur";
        case EffectKernel::CropTransform:
            return "crop_transform";
        case EffectKernel::ColorGrade:
            return "color_grade";
        case EffectKernel::InvertColors:
            return "invert_colors";
        case EffectKernel::ToneCurve:
            return "tone_curve";
        case EffectKernel::Lut:
            return "lut";
        case EffectKernel::Denoise:
            return "denoise";
        case EffectKernel::SecondaryGrade:
            return "secondary_grade";
        case EffectKernel::Transition:
            return "transition";
    }
    return "unknown";
}

std::optional<EffectType> effectTypeForKernel(EffectKernel kernel) noexcept {
    switch (kernel) {
        case EffectKernel::Brightness:
            return EffectType::Brightness;
        case EffectKernel::Contrast:
            return EffectType::Contrast;
        case EffectKernel::Blur:
            return EffectType::Blur;
        case EffectKernel::CropTransform:
            return EffectType::CropTransform;
        case EffectKernel::ColorGrade:
            return EffectType::ColorGrade;
        case EffectKernel::InvertColors:
            return EffectType::InvertColors;
        case EffectKernel::ToneCurve:
            return EffectType::ToneCurve;
        case EffectKernel::Lut:
            return EffectType::Lut;
        case EffectKernel::Denoise:
            return EffectType::Denoise;
        case EffectKernel::SecondaryGrade:
            return EffectType::SecondaryGrade;
        case EffectKernel::Transition:
            return std::nullopt;  // no per-clip EffectType
    }
    return std::nullopt;
}

std::optional<EffectKernel> kernelForEffectType(EffectType type) noexcept {
    switch (type) {
        case EffectType::Brightness:
            return EffectKernel::Brightness;
        case EffectType::Contrast:
            return EffectKernel::Contrast;
        case EffectType::Blur:
            return EffectKernel::Blur;
        case EffectType::CropTransform:
            return EffectKernel::CropTransform;
        case EffectType::ColorGrade:
            return EffectKernel::ColorGrade;
        case EffectType::InvertColors:
            return EffectKernel::InvertColors;
        case EffectType::ToneCurve:
            return EffectKernel::ToneCurve;
        case EffectType::Lut:
            return EffectKernel::Lut;
        case EffectType::Denoise:
            return EffectKernel::Denoise;
        case EffectType::SecondaryGrade:
            return EffectKernel::SecondaryGrade;
        case EffectType::ChromaKey:
        case EffectType::CornerPin:
        case EffectType::ShapeMask:
            return std::nullopt;  // Runs in the shared software compositor.
        case EffectType::Custom:
            return std::nullopt;  // caller-supplied kernel
    }
    return std::nullopt;
}

std::string_view effectKernelSource(EffectKernel kernel) noexcept {
    switch (kernel) {
        case EffectKernel::Brightness:
            return kBrightnessSrc;
        case EffectKernel::Contrast:
            return kContrastSrc;
        case EffectKernel::Blur:
            return kBlurSrc;
        case EffectKernel::CropTransform:
            return kCropTransformSrc;
        case EffectKernel::ColorGrade:
            return kColorGradeSrc;
        case EffectKernel::InvertColors:
            return kInvertColorsSrc;
        case EffectKernel::ToneCurve:
            return kToneCurveSrc;
        case EffectKernel::Lut:
            return kLutSrc;
        case EffectKernel::Denoise:
            return kDenoiseSrc;
        case EffectKernel::SecondaryGrade:
            return kSecondaryGradeSrc;
        case EffectKernel::Transition:
            return kTransitionSrc;
    }
    return {};
}

bool shadercAvailable() noexcept {
#if defined(PALMIER_HAVE_SHADERC)
    return true;
#else
    return false;
#endif
}

Result<SpirvModule> compileEffectKernel([[maybe_unused]] EffectKernel kernel) {
#if defined(PALMIER_HAVE_SHADERC)
    const std::string_view source = effectKernelSource(kernel);
    const std::string_view name = effectKernelName(kernel);

    shaderc::Compiler compiler;
    shaderc::CompileOptions options;
    options.SetOptimizationLevel(shaderc_optimization_level_performance);

    const shaderc::SpvCompilationResult result =
        compiler.CompileGlslToSpv(source.data(), source.size(), shaderc_glsl_compute_shader,
                                  std::string(name).c_str(), "main", options);

    if (result.GetCompilationStatus() != shaderc_compilation_status_success) {
        return err<SpirvModule>(makeError(ErrorCode::Internal,
                                          "EffectKernels: failed to compile '" + std::string(name) +
                                              "' GLSL to SPIR-V: " + result.GetErrorMessage()));
    }

    SpirvModule module;
    module.code.assign(result.cbegin(), result.cend());
    module.entryPoint = "main";
    if (!module.valid()) {
        return err<SpirvModule>(makeError(
            ErrorCode::Internal, "EffectKernels: shaderc produced an empty SPIR-V module for '" +
                                     std::string(name) + "'"));
    }
    return module;
#else
    return err<SpirvModule>(
        unsupported("EffectKernels: shaderc is not compiled into this build; GLSL cannot be "
                    "compiled to SPIR-V (the software effect path remains available)"));
#endif
}

Result<EffectKernelRegistry> EffectKernelRegistry::build() {
    if (!shadercAvailable()) {
        return err<EffectKernelRegistry>(
            unsupported("EffectKernelRegistry::build: shaderc is not available in this build"));
    }

    EffectKernelRegistry registry;
    for (const EffectKernel kernel : allEffectKernels()) {
        Result<SpirvModule> compiled = compileEffectKernel(kernel);
        if (compiled.isError()) {
            return err<EffectKernelRegistry>(std::move(compiled).error());
        }
        registry.modules_.emplace(kernel, std::move(compiled).value());
    }
    return registry;
}

const SpirvModule* EffectKernelRegistry::module(EffectKernel kernel) const noexcept {
    const auto it = modules_.find(kernel);
    return it == modules_.end() ? nullptr : &it->second;
}

std::size_t EffectKernelRegistry::registerWith(Compositor& compositor) const {
    std::size_t registered = 0;
    for (const auto& [kernel, module] : modules_) {
        const std::optional<EffectType> type = effectTypeForKernel(kernel);
        if (!type) continue;  // Transition is not a per-clip EffectType.
        compositor.registerEffect(*type, module);
        ++registered;
    }
    return registered;
}

}  // namespace palmier::gpu
