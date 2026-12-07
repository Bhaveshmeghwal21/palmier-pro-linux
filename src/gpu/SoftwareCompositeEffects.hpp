// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_GPU_SOFTWARECOMPOSITEEFFECTS_HPP
#define PALMIER_GPU_SOFTWARECOMPOSITEEFFECTS_HPP

#include <cstddef>
#include <cstdint>

namespace palmier {

struct ChromaKeyValues;
struct Effect;
struct ShapeMaskValues;

namespace gpu::detail {

void applyChromaKey(std::uint8_t* rgba, std::size_t pixels, const ChromaKeyValues& key) noexcept;
void applyCornerPin(const Effect& effect, std::uint8_t* rgba, std::uint32_t width,
                    std::uint32_t height);
void applyShapeMask(std::uint8_t* rgba, std::uint32_t width, std::uint32_t height,
                    const ShapeMaskValues& mask) noexcept;

}  // namespace gpu::detail
}  // namespace palmier

#endif
