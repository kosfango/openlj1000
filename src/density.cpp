// SPDX-License-Identifier: GPL-2.0-or-later
#include "lj1005/protocol.hpp"
#include <array>
#include <stdexcept>

namespace Lj1005 {
    namespace {
        // Ordered screen. Shift its phase across tiles to avoid locking it to GDI's halftone.
        constexpr std::uint8_t rank[8][8] = {
            {0,48,12,60,3,51,15,63}, {32,16,44,28,35,19,47,31},
            {8,56,4,52,11,59,7,55}, {40,24,36,20,43,27,39,23},
            {2,50,14,62,1,49,13,61}, {34,18,46,30,33,17,45,29},
            {10,58,6,54,9,57,5,53}, {42,26,38,22,41,25,37,21}
        };
        constexpr std::array<unsigned,5> thresholds{24,12,0,16,32};
    }

    void AdjustPrintDensity(Raster& raster, unsigned level) {
        if (level < 1 || level > thresholds.size())
            throw std::invalid_argument("Invalid print density");
        if (level == 3)
            return;
        const auto stride = (raster.width + 7) / 8;
        if (raster.pixels.size() != std::size_t(stride) * raster.height)
            throw std::invalid_argument("Invalid raster dimensions");
        const auto source = raster.pixels;
        for (std::uint32_t y = 0; y < raster.height; ++y) {
            for (std::uint32_t col = 0; col < stride; ++col) {
                const auto pos = std::size_t(y) * stride + col;
                const unsigned center = source[pos];
                // Lighten marked dots. Darken only neighbours of original marks,
                // preserving the white background and preventing cascading growth.
                unsigned candidates = center;
                if (level > 3) {
                    unsigned adjacent = (center << 1) | (center >> 1);
                    if (col) adjacent |= (source[pos-1] & 1) << 7;
                    if (col+1 < stride) adjacent |= source[pos+1] >> 7;
                    if (y) adjacent |= source[pos-stride];
                    if (y+1 < raster.height) adjacent |= source[pos+stride];
                    candidates = adjacent & ~center & 0xff;
                }
                if (!candidates)
                    continue;
                unsigned mask = 0;
                for (unsigned bit = 0; bit < 8 && col*8+bit < raster.width; ++bit) {
                    const auto value = rank[(y + 3*col) % 8][(bit + 5*(y/8) + col) % 8];
                    if (value < thresholds[level-1])
                        mask |= 0x80u >> bit;
                }
                raster.pixels[pos] ^= static_cast<std::uint8_t>(candidates & mask);
            }
        }
    }
}
