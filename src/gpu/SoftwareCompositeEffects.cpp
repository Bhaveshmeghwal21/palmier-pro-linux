// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpu/SoftwareCompositeEffects.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "core/Effect.hpp"

namespace palmier::gpu::detail {
namespace {

std::uint8_t toByte(double value) noexcept {
    return static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0) + 0.5);
}

double ellipseDistance(double x, double y, double radiusX, double radiusY, bool feathered) {
    const double u = x / radiusX;
    const double v = y / radiusY;
    const double radiusSquared = u * u + v * v;
    if (!feathered) return radiusSquared - 1.0;

    // Convert the dimensionless contour to an approximate distance in pixels
    // by dividing by its gradient. Cap the interior distance at the short radius.
    const double shortRadius = std::min(radiusX, radiusY);
    if (radiusSquared == 0.0) return -shortRadius;
    const double gradientX = u / radiusX;
    const double gradientY = v / radiusY;
    const double gradient = std::sqrt(gradientX * gradientX + gradientY * gradientY);
    const double radius = std::sqrt(radiusSquared);
    return std::max(-shortRadius, (radius - 1.0) * (radius / gradient));
}

void samplePinnedFrame(const std::vector<std::uint8_t>& source, std::uint32_t width,
                       std::uint32_t height, double x, double y, std::uint8_t* pixel) {
    const double u = std::clamp(x, 0.0, static_cast<double>(width - 1));
    const double v = std::clamp(y, 0.0, static_cast<double>(height - 1));
    const auto x0 = static_cast<std::uint32_t>(u);
    const auto y0 = static_cast<std::uint32_t>(v);
    const auto x1 = std::min(x0 + 1, width - 1);
    const auto y1 = std::min(y0 + 1, height - 1);
    const double dx = u - x0;
    const double dy = v - y0;
    const auto offset = [width](std::uint32_t ix, std::uint32_t iy) {
        return (static_cast<std::size_t>(iy) * width + ix) * 4;
    };
    const std::array offsets{offset(x0, y0), offset(x1, y0), offset(x0, y1), offset(x1, y1)};
    const std::array weights{(1.0 - dx) * (1.0 - dy), dx * (1.0 - dy), (1.0 - dx) * dy, dx * dy};
    std::array<double, 3> channels{};
    double alpha = 0.0;
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        const std::size_t at = offsets[i];
        const double weightedAlpha = source[at + 3] * weights[i];
        alpha += weightedAlpha;
        for (std::size_t channel = 0; channel < channels.size(); ++channel) {
            channels[channel] += source[at + channel] * weightedAlpha;
        }
    }
    for (std::size_t channel = 0; channel < channels.size(); ++channel) {
        pixel[channel] = alpha > 0.0 ? toByte(channels[channel] / alpha) : 0;
    }
    pixel[3] = toByte(alpha);
}

}  // namespace

void applyChromaKey(std::uint8_t* rgba, std::size_t pixels, const ChromaKeyValues& key) noexcept {
    const double keyRedGreen = key.keyR - key.keyG;
    const double keyBlueGreen = key.keyB - key.keyG;
    const double keyRedBlue = key.keyR - key.keyB;
    const std::array keyRgb{key.keyR, key.keyG, key.keyB};
    const auto dominant = static_cast<std::size_t>(
        std::max_element(keyRgb.cbegin(), keyRgb.cend()) - keyRgb.cbegin());
    const auto second = (dominant + 1) % keyRgb.size();
    const auto third = (dominant + 2) % keyRgb.size();
    const bool despill =
        key.spill > 0.0 && keyRgb[dominant] > std::max(keyRgb[second], keyRgb[third]);
    for (std::size_t i = 0; i < pixels; ++i) {
        std::uint8_t* pixel = rgba + i * 4;
        const double redGreen = (pixel[0] - pixel[1]) / 255.0;
        const double blueGreen = (pixel[2] - pixel[1]) / 255.0;
        const double redBlue = (pixel[0] - pixel[2]) / 255.0;
        // Channel differences respond to chroma and cancel a uniform brightness shift.
        const double distance =
            0.5 * std::max({std::abs(redGreen - keyRedGreen), std::abs(blueGreen - keyBlueGreen),
                            std::abs(redBlue - keyRedBlue)});
        if (distance <= key.tolerance) {
            pixel[3] = 0;
        } else if (key.softness > 0.0 && distance < key.tolerance + key.softness) {
            const double edge = (distance - key.tolerance) / key.softness;
            const double coverage = edge * edge * (3.0 - 2.0 * edge);
            pixel[3] = toByte(pixel[3] * coverage);
            if (despill) {
                const int excess = pixel[dominant] - std::max(pixel[second], pixel[third]);
                pixel[dominant] =
                    toByte(pixel[dominant] - std::max(0, excess) * key.spill * (1.0 - coverage));
            }
        }
    }
}

void applyShapeMask(std::uint8_t* rgba, std::uint32_t width, std::uint32_t height,
                    const ShapeMaskValues& mask) noexcept {
    const bool ellipse = mask.shape == ShapeMaskShape::Ellipse;
    const double feather = mask.feather * std::min(width, height);
    const bool empty = mask.width == 0.0 || mask.height == 0.0;
    const bool full = !ellipse && feather == 0.0 && mask.width == 1.0 && mask.height == 1.0 &&
                      mask.centerX == 0.5 && mask.centerY == 0.5;
    if (empty || full) {
        if (full != mask.invert) return;
        const std::size_t pixels = static_cast<std::size_t>(width) * height;
        for (std::size_t i = 0; i < pixels; ++i) rgba[i * 4 + 3] = 0;
        return;
    }

    const double centerX = mask.centerX * width;
    const double centerY = mask.centerY * height;
    // The radii can be subpixel. A small positive floor keeps the ellipse's
    // squared distances finite even for extremely small nonzero inputs.
    const double radiusX = std::max(mask.width * width * 0.5, 1e-9);
    const double radiusY = std::max(mask.height * height * 0.5, 1e-9);
    for (std::uint32_t y = 0; y < height; ++y) {
        const double dy = std::abs(static_cast<double>(y) + 0.5 - centerY);
        for (std::uint32_t x = 0; x < width; ++x) {
            const double dx = std::abs(static_cast<double>(x) + 0.5 - centerX);
            double distance;
            if (ellipse) {
                distance = ellipseDistance(dx, dy, radiusX, radiusY, feather > 0.0);
            } else {
                const double edgeX = dx - radiusX;
                const double edgeY = dy - radiusY;
                distance = std::max(edgeX, edgeY);
                if (feather > 0.0 && edgeX > 0.0 && edgeY > 0.0) {
                    distance = std::sqrt(edgeX * edgeX + edgeY * edgeY);
                }
            }
            double coverage = distance <= 0.0 ? 1.0 : 0.0;
            if (feather > 0.0) {
                const double edge = std::clamp(0.5 - distance / feather, 0.0, 1.0);
                coverage = edge * edge * (3.0 - 2.0 * edge);
            }
            const double weight = mask.invert ? 1.0 - coverage : coverage;
            auto& alpha = rgba[(static_cast<std::size_t>(y) * width + x) * 4 + 3];
            alpha = toByte(alpha * weight);
        }
    }
}

struct PinPoint {
    double x;
    double y;
    bool operator==(const PinPoint&) const = default;
};

void applyCornerPin(const Effect& effect, std::uint8_t* rgba, std::uint32_t width,
                    std::uint32_t height) {
    constexpr std::array<PinPoint, 4> identity{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    const auto coordinate = [&](const char* name, double fallback) {
        const auto found = effect.parameters.find(name);
        const double value = found == effect.parameters.end() ? fallback : found->second;
        return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : fallback;
    };
    const std::array<PinPoint, 4> corners{{
        {coordinate("topLeftX", 0.0), coordinate("topLeftY", 0.0)},
        {coordinate("topRightX", 1.0), coordinate("topRightY", 0.0)},
        {coordinate("bottomRightX", 1.0), coordinate("bottomRightY", 1.0)},
        {coordinate("bottomLeftX", 0.0), coordinate("bottomLeftY", 1.0)},
    }};
    if (corners == identity) return;

    // Consecutive clockwise turns ensure the quad is convex and has four distinct corners.
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const auto& a = corners[i];
        const auto& b = corners[(i + 1) % corners.size()];
        const auto& c = corners[(i + 2) % corners.size()];
        if ((b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x) <= 1e-8) return;
    }

    const auto& [topLeft, topRight, bottomRight, bottomLeft] = corners;
    const double dx1 = topRight.x - bottomRight.x;
    const double dy1 = topRight.y - bottomRight.y;
    const double dx2 = bottomLeft.x - bottomRight.x;
    const double dy2 = bottomLeft.y - bottomRight.y;
    const double dx3 = topLeft.x - topRight.x + bottomRight.x - bottomLeft.x;
    const double dy3 = topLeft.y - topRight.y + bottomRight.y - bottomLeft.y;
    const double denominator = dx1 * dy2 - dx2 * dy1;
    const double g = (dx3 * dy2 - dx2 * dy3) / denominator;
    const double h = (dx1 * dy3 - dx3 * dy1) / denominator;

    // Invert the unit-square-to-quad projective map. The determinant cancels
    // when the homogeneous coordinates are divided by their last component.
    const double a = topRight.x - topLeft.x + g * topRight.x;
    const double b = bottomLeft.x - topLeft.x + h * bottomLeft.x;
    const double c = topLeft.x;
    const double d = topRight.y - topLeft.y + g * topRight.y;
    const double e = bottomLeft.y - topLeft.y + h * bottomLeft.y;
    const double f = topLeft.y;
    const std::array inverse{
        e - f * h,     c * h - b,     b * f - c * e, f * g - d,     a - c * g,
        c * d - a * f, d * h - e * g, b * g - a * h, a * e - b * d,
    };

    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4;
    const std::vector<std::uint8_t> source(rgba, rgba + bytes);
    for (std::uint32_t y = 0; y < height; ++y) {
        const double v = (static_cast<double>(y) + 0.5) / height;
        for (std::uint32_t x = 0; x < width; ++x) {
            const double u = (static_cast<double>(x) + 0.5) / width;
            const double w = inverse[6] * u + inverse[7] * v + inverse[8];
            auto* pixel = rgba + (static_cast<std::size_t>(y) * width + x) * 4;
            if (std::abs(w) <= 1e-12) {
                std::fill_n(pixel, 4, 0);
                continue;
            }
            const double sx = (inverse[0] * u + inverse[1] * v + inverse[2]) / w;
            const double sy = (inverse[3] * u + inverse[4] * v + inverse[5]) / w;
            if (sx < 0.0 || sx > 1.0 || sy < 0.0 || sy > 1.0) {
                std::fill_n(pixel, 4, 0);
                continue;
            }
            samplePinnedFrame(source, width, height, sx * width - 0.5, sy * height - 0.5, pixel);
        }
    }
}

}  // namespace palmier::gpu::detail
