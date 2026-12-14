// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
#pragma once

#include <cstring>
#include "alignment.hpp"

namespace Lj1005::Alignment {
    inline constexpr DWORD SIGNATURE = 0x35303031; // "1005"
    inline constexpr DWORD ALIGNMENT_DEVMODE_VERSION = 2;
    inline constexpr DWORD DEVMODE_VERSION = 3;
    inline constexpr DWORD PLUGIN_VERSION = 0x00010000;

    inline constexpr DWORD QUALITY_ECONOMODE = 1 << 0;
    inline constexpr DWORD QUALITY_LIGHTER_HALFTONE = 1 << 1;
    inline constexpr DWORD QUALITY_RET = 1 << 2;
    inline constexpr DWORD QUALITY_BLACK_TEXT = 1 << 3;
    inline constexpr DWORD QUALITY_MASK =
        QUALITY_ECONOMODE | QUALITY_LIGHTER_HALFTONE | QUALITY_RET | QUALITY_BLACK_TEXT;

    struct AlignmentDevMode {
        OEM_DMEXTRAHEADER header;
        Shift shift;
        Units units;
    };

    struct PrivateDevMode {
        OEM_DMEXTRAHEADER header;
        Shift shift;
        Units units;
        DWORD quality;
    };

    inline PrivateDevMode DefaultDevMode() {
        return {{sizeof(PrivateDevMode), SIGNATURE, DEVMODE_VERSION}, {}, Units::millimeters, QUALITY_RET};
    }

    inline bool HasCurrentDevMode(const void* input) {
        if (!input)
            return false;
        const auto& header = *static_cast<const OEM_DMEXTRAHEADER*>(input);
        return header.dwSignature == SIGNATURE && header.dwVersion == DEVMODE_VERSION &&
               header.dwSize == sizeof(PrivateDevMode);
    }

    inline PrivateDevMode ReadDevMode(const void* input) {
        auto result = DefaultDevMode();
        // Version 1 only stored the header. Version 2 added alignment without quality settings.
        Shift shift{};
        auto units = Units::millimeters;
        if (HasCurrentDevMode(input)) {
            const auto& saved = *static_cast<const PrivateDevMode*>(input);
            shift = saved.shift;
            units = saved.units;
            result.quality = saved.quality & QUALITY_MASK;
        }
        else if (input) {
            const auto& header = *static_cast<const OEM_DMEXTRAHEADER*>(input);
            if (header.dwSignature == SIGNATURE && header.dwVersion == ALIGNMENT_DEVMODE_VERSION &&
                header.dwSize == sizeof(AlignmentDevMode)) {
                const auto& saved = *static_cast<const AlignmentDevMode*>(input);
                shift = saved.shift;
                units = saved.units;
            }
        }
        if (IsValid(shift.x) && IsValid(shift.y))
            result.shift = shift;
        if (units == Units::inches)
            result.units = units;
        return result;
    }

    inline HRESULT DevMode(DWORD mode, POEMDMPARAM param) {
        if (!param)
            return E_POINTER;
        if (mode == OEMDM_SIZE) {
            param->cbBufSize = sizeof(PrivateDevMode);
            return S_OK;
        }
        if (mode != OEMDM_DEFAULT && mode != OEMDM_CONVERT && mode != OEMDM_MERGE)
            return E_NOTIMPL;
        if (!param->pOEMDMOut || param->cbBufSize < sizeof(PrivateDevMode))
            return E_INVALIDARG;
        const auto settings = mode == OEMDM_DEFAULT ? DefaultDevMode() : ReadDevMode(param->pOEMDMIn);
        std::memcpy(param->pOEMDMOut, &settings, sizeof(settings));
        return S_OK;
    }

    inline HRESULT WriteInfo(DWORD value, PVOID buffer, DWORD size, PDWORD needed) {
        if (!needed)
            return E_POINTER;
        *needed = sizeof(value);
        if (!buffer)
            return S_OK;
        if (size < sizeof(value)) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return E_FAIL;
        }
        std::memcpy(buffer, &value, sizeof(value));
        return S_OK;
    }

    inline HRESULT GetInfo(DWORD mode, PVOID buffer, DWORD size, PDWORD needed) {
        if (!needed)
            return E_POINTER;
        switch (mode) {
        case OEMGI_GETSIGNATURE:
            return WriteInfo(SIGNATURE, buffer, size, needed);
        case OEMGI_GETINTERFACEVERSION:
            return WriteInfo(PRINTER_OEMINTF_VERSION, buffer, size, needed);
        case OEMGI_GETVERSION:
            return WriteInfo(PLUGIN_VERSION, buffer, size, needed);
        default:
            *needed = 0;
            return E_NOTIMPL;
        }
    }
}
