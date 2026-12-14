// SPDX-License-Identifier: GPL-2.0-or-later
#include "lj1005/protocol.hpp"
#include <bit>
#include <cstdio>
#include <stdexcept>

int main() {
    // Non-byte-aligned width exercises padding and row boundaries.
    const unsigned width = 67, height = 25, stride = (width+7)/8;
    Lj1005::Raster original{width, height, Lj1005::Bytes(stride*height)};
    for (unsigned y=4; y<height-4; ++y)
        for (unsigned x=4; x<width-4; ++x)
            if ((x+y)%2 == 0)
                original.pixels[y*stride+x/8] |= 0x80u >> (x%8);

    unsigned previous = 0;
    for (unsigned level=1; level<=5; ++level) {
        auto page = original;
        Lj1005::AdjustPrintDensity(page, level);
        if (level == 3 && page.pixels != original.pixels)
            throw std::runtime_error("Normal density must preserve the raster");
        unsigned count = 0;
        for (unsigned y=0; y<height; ++y) {
            for (unsigned x=0; x<stride*8; ++x) {
                const bool black = page.pixels[y*stride+x/8] & (0x80u >> (x%8));
                if (black && (x<3 || x>=width-3 || y<3 || y>=height-3))
                    throw std::runtime_error("Density introduced a mark in the blank margin or padding");
                count += black;
            }
        }
        if (count <= previous)
            throw std::runtime_error("Increasing density must darken halftones");
        previous = count;
    }
    return 0;
}
