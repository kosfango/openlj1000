// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <string>

namespace Lj1005 {
    inline constexpr std::array<unsigned, 5> PrintDensities{0, 16, 32, 48, 63};

    // A print-to-file document remains a valid standalone PJL/ZjStream job.
    inline std::string DensityPrefix(unsigned density) {
        return "\x1b%-12345X@PJL SET DENSITY=" + std::to_string(density) +
               "\r\n@PJL ENTER LANGUAGE=ZJS\r\n";
    }
}
