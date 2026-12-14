// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
#include "lj1005/runtime_constants.hpp"
#include <windows.h>
#include <objbase.h>
#pragma warning(push)
#pragma warning(disable : 4005) // SDK ddraw.h duplicates CO_E_NOTINITIALIZED.
#include <winddi.h>
#pragma warning(pop)
#include <compstui.h>
// Historical SDK switch exposes rendering types; this DLL runs entirely in user mode.
#define KERNEL_MODE
#include <printoem.h>
#include <initguid.h>
#include <prcomoem.h>
#include "lj1005/protocol.hpp"
#include "lj1005/density.hpp"
#include "alignment_devmode.hpp"
#include <algorithm>
#include <array>
#include <string>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>

namespace {
    std::atomic<long> objects{0}, locks{0};
    constexpr DWORD START_DOCUMENT_COMMAND = 1;
    constexpr DWORD START_PAGE_COMMAND = 2;
    constexpr DWORD END_PAGE_COMMAND = 3;
    constexpr DWORD END_DOCUMENT_COMMAND = 4;
    constexpr DWORD SET_COLUMN_COMMAND = 5;
    constexpr DWORD SET_ROW_COMMAND = 6;
    // Paired with the CmdSelect callbacks in ol1000.gpd.
    constexpr DWORD ECONOMODE_OFF_COMMAND = 7, ECONOMODE_ON_COMMAND = 8;
    constexpr DWORD FIRST_DENSITY_COMMAND = 9;
    constexpr std::size_t SCANLINE_ALIGNMENT_BYTES = 4;
    constexpr ULONG BLACK_PALETTE_INDEX = 0; // GDI monochrome surface palette.

    struct Device {
        Lj1005::Raster raster;
        Lj1005::PageOptions options;
        Lj1005::Alignment::Shift shift;
        PFN_DrvTextOut textOut = nullptr;
        bool blackText = false;
        unsigned densityLevel = 3;
        std::uint32_t outputWidth = 0, outputHeight = 0;
        std::uint32_t originX = 0, originY = 0;
        std::uint32_t row = 0, page = 0;
        bool inDocument = false, inPage = false, failed = false;
    };

    BOOL APIENTRY TextOutInBlack(SURFOBJ* surface, STROBJ* glyphs, FONTOBJ* font, CLIPOBJ* clip, RECTL* extra,
                                 RECTL* opaque, BRUSHOBJ* foreground, BRUSHOBJ* background, POINTL* origin, MIX mix) {
        auto* dev = reinterpret_cast<PDEVOBJ>(surface->dhpdev);
        auto* device = dev ? static_cast<const Device*>(dev->pdevOEM) : nullptr;
        if (!device || !device->textOut)
            return FALSE;
        BRUSHOBJ black{BLACK_PALETTE_INDEX, nullptr, 0};
        return device->textOut(surface, glyphs, font, clip, extra, opaque, device->blackText ? &black : foreground,
                               background, origin, mix);
    }

    DRVFN hooks[] = {{INDEX_DrvTextOut, reinterpret_cast<PFN>(TextOutInBlack)}};

    class Render final : public IPrintOemUni {
        std::atomic<ULONG> refs{1};
        IPrintOemDriverUni* helper = nullptr;

        HRESULT Spool(PDEVOBJ dev, Lj1005::Bytes bytes) {
            if (!helper)
                return E_UNEXPECTED;
            std::size_t pos = 0;
            while (pos < bytes.size()) {
                DWORD written = 0;
                const auto count = static_cast<DWORD>(
                    std::min<std::size_t>(Lj1005::Runtime::TRANSFER_CHUNK_BYTES, bytes.size() - pos));
                auto hr = helper->DrvWriteSpoolBuf(dev, bytes.data() + pos, count, &written);
                if (FAILED(hr))
                    return hr;
                if (!written || written > count)
                    return E_FAIL;
                pos += written;
            }
            return S_OK;
        }

    public:
        Render() {
            ++objects;
        }

        ~Render() {
            if (helper)
                helper->Release();
            --objects;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
            if (!out)
                return E_POINTER;
            *out = nullptr;
            if (id == IID_IUnknown || id == IID_IPrintOemUni || id == IID_IPrintOemEngine ||
                id == IID_IPrintOemCommon) {
                *out = static_cast<IPrintOemUni*>(this);
                AddRef();
                return S_OK;
            }
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() override {
            return ++refs;
        }

        ULONG STDMETHODCALLTYPE Release() override {
            auto n = --refs;
            if (!n)
                delete this;
            return n;
        }

        HRESULT STDMETHODCALLTYPE GetInfo(DWORD mode, PVOID buffer, DWORD size, PDWORD needed) override {
            return Lj1005::Alignment::GetInfo(mode, buffer, size, needed);
        }

        HRESULT STDMETHODCALLTYPE DevMode(DWORD mode, POEMDMPARAM param) override {
            return Lj1005::Alignment::DevMode(mode, param);
        }

        HRESULT STDMETHODCALLTYPE EnableDriver(DWORD, DWORD size, PDRVENABLEDATA data) override {
            if (!data || size < sizeof(*data))
                return E_INVALIDARG;
            data->iDriverVersion = PRINTER_OEMINTF_VERSION;
            data->c = ARRAYSIZE(hooks);
            data->pdrvfn = hooks;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE DisableDriver() override {
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE EnablePDEV(PDEVOBJ dev, PWSTR, ULONG, HSURF*, ULONG infoSize, GDIINFO* info, ULONG,
                                             DEVINFO*, DRVENABLEDATA* original, PDEVOEM* out) override {
            if (!out)
                return E_POINTER;
            *out = nullptr;
            if (!dev || !info || infoSize < sizeof(GDIINFO) || !dev->pPublicDM)
                return E_INVALIDARG;
            using namespace Lj1005::Protocol;
            const auto dpi = info->ulLogPixelsX;
            if ((dpi != RESOLUTION_DPI && dpi != DRAFT_RESOLUTION_DPI) || info->ulLogPixelsY != dpi ||
                !info->ulHorzRes || !info->ulVertRes ||
                info->ulHorzRes > Lj1005::Protocol::MAX_RASTER_DIMENSION_PIXELS ||
                info->ulVertRes > Lj1005::Protocol::MAX_RASTER_DIMENSION_PIXELS)
                return E_INVALIDARG;
            try {
                auto d = std::make_unique<Device>();
                d->raster.width = info->ulHorzRes;
                d->raster.height = info->ulVertRes;
                // LANDSCAPE_CC270 rotates into portrait device coordinates before FilterGraphics.
                const bool landscape = dev->pPublicDM->dmOrientation == DMORIENT_LANDSCAPE;
                if (landscape)
                    std::swap(d->raster.width, d->raster.height);
                const bool letter = dev->pPublicDM->dmPaperSize == DMPAPER_LETTER;
                const bool draft = dpi == DRAFT_RESOLUTION_DPI;
                const auto settings = Lj1005::Alignment::ReadDevMode(dev->pOEMDM);
                d->shift = Lj1005::Alignment::DeviceDots(settings.shift, landscape, dpi);
                d->options.paper = letter ? LETTER_PAPER : A4_PAPER;
                d->options.dpi = dpi;
                d->options.economode = (settings.quality & Lj1005::Alignment::QUALITY_ECONOMODE) != 0;
                d->options.ret = (settings.quality & Lj1005::Alignment::QUALITY_RET) != 0;
                d->blackText = (settings.quality & Lj1005::Alignment::QUALITY_BLACK_TEXT) != 0;
                if (original && original->pdrvfn)
                    for (ULONG i = 0; i < original->c; ++i)
                        if (original->pdrvfn[i].iFunc == INDEX_DrvTextOut) {
                            d->textOut = reinterpret_cast<PFN_DrvTextOut>(original->pdrvfn[i].pfn);
                            break;
                        }
                if (settings.quality & Lj1005::Alignment::QUALITY_LIGHTER_HALFTONE) {
                    constexpr ULONG ABSORPTION_MASK = HT_FLAG_INK_HIGH_ABSORPTION | HT_FLAG_INK_ABSORPTION_INDICES;
                    info->flHTFlags = (info->flHTFlags & ~ABSORPTION_MASK) | HT_FLAG_HIGH_INK_ABSORPTION;
                }
                d->outputWidth = draft ? (letter ? DRAFT_LETTER_WIDTH_PIXELS : DRAFT_A4_WIDTH_PIXELS)
                                       : (letter ? LETTER_PRINTABLE_WIDTH_PIXELS : A4_WIDTH_PIXELS);
                d->outputHeight = draft ? (letter ? DRAFT_LETTER_HEIGHT_PIXELS : DRAFT_A4_HEIGHT_PIXELS)
                                        : (letter ? LETTER_PRINTABLE_HEIGHT_PIXELS : A4_HEIGHT_PIXELS);
                // XP sends both 300 dpi sizes, and 600 dpi Letter, from the printable origin.
                // Preserve the full-sheet A4 raster and embedded margins at 600 dpi.
                if (!draft && !letter) {
                    d->originX = static_cast<std::uint32_t>(std::max<LONG>(0, info->ptlPhysOffset.x));
                    d->originY = static_cast<std::uint32_t>(std::max<LONG>(0, info->ptlPhysOffset.y));
                }
                // MaxCopies=1: Unidrv performs copy expansion, keeping document ordering consistent.
                *out = static_cast<PDEVOEM>(d.release());
                return S_OK;
            }
            catch (...) {
                return E_OUTOFMEMORY;
            }
        }

        HRESULT STDMETHODCALLTYPE DisablePDEV(PDEVOBJ dev) override {
            if (!dev)
                return E_POINTER;
            delete static_cast<Device*>(dev->pdevOEM);
            dev->pdevOEM = nullptr;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE ResetPDEV(PDEVOBJ oldDev, PDEVOBJ newDev) override {
            if (!oldDev || !newDev || !oldDev->pdevOEM || !newDev->pdevOEM)
                return E_INVALIDARG;
            auto& old = *static_cast<Device*>(oldDev->pdevOEM);
            auto& next = *static_cast<Device*>(newDev->pdevOEM);
            if (old.inPage)
                return E_FAIL;
            if (old.inDocument)
                next.densityLevel = old.densityLevel;
            next.page = old.page;
            next.inDocument = old.inDocument;
            next.failed = old.failed;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE PublishDriverInterface(IUnknown* unknown) override {
            if (!unknown)
                return E_POINTER;
            if (helper)
                return S_OK;
            return unknown->QueryInterface(IID_IPrintOemDriverUni, reinterpret_cast<void**>(&helper));
        }

        HRESULT STDMETHODCALLTYPE GetImplementedMethod(PSTR name) override {
            if (!name)
                return E_POINTER;
            return !std::strcmp(name, "CommandCallback") || !std::strcmp(name, "FilterGraphics") ? S_OK : S_FALSE;
        }

        HRESULT STDMETHODCALLTYPE CommandCallback(PDEVOBJ dev, DWORD id, DWORD count, PDWORD params,
                                                  INT* result) override {
            if (!dev || !dev->pdevOEM || !result)
                return E_POINTER;
            *result = 0;
            auto& d = *static_cast<Device*>(dev->pdevOEM);
            try {
                HRESULT hr = S_OK;
                if (id >= FIRST_DENSITY_COMMAND && id < FIRST_DENSITY_COMMAND + Lj1005::PrintDensities.size()) {
                    if (!d.inDocument)
                        d.densityLevel = id - FIRST_DENSITY_COMMAND + 1;
                }
                else if (id == ECONOMODE_OFF_COMMAND || id == ECONOMODE_ON_COMMAND) {
                    d.options.economode = id == ECONOMODE_ON_COMMAND;
                }
                else if (id == START_DOCUMENT_COMMAND) {
                    // Unidrv repeats DOC_SETUP after ResetDC. ResetPDEV carries the
                    // active document across: never inject another JZJZ/START_DOC.
                    if (d.inDocument)
                        return (!d.inPage && !d.failed) ? S_OK : E_FAIL;
                    d.page = 0;
                    d.failed = false;
                    d.inPage = false;
                    d.inDocument = true;
                    // Density is a job-scoped PJL setting. Keep it outside every ZjStream page.
                    const auto prefix = Lj1005::DensityPrefix(Lj1005::PrintDensities[d.densityLevel - 1]);
                    auto document = Lj1005::BeginDocument();
                    document.insert(document.begin(), prefix.begin(), prefix.end());
                    hr = Spool(dev, std::move(document));
                }
                else if (id == START_PAGE_COMMAND) {
                    if (!d.inDocument || d.inPage || d.failed)
                        return E_FAIL;
                    d.raster.pixels.assign(std::size_t((d.raster.width + 7) / 8) * d.raster.height, 0);
                    d.row = 0;
                    d.inPage = true;
                }
                else if (id == END_PAGE_COMMAND) {
                    if (!d.inPage || d.failed) {
                        d.failed = true;
                        return E_FAIL;
                    }
                    auto sheet = Lj1005::PlaceOnSheet(d.raster, d.outputWidth, d.outputHeight, d.originX, d.originY,
                                                      d.shift.x, d.shift.y);
                    Lj1005::AdjustPrintDensity(sheet, d.densityLevel);
                    hr = Spool(dev, Lj1005::EncodePage(sheet, d.options, ++d.page));
                    d.inPage = false;
                }
                else if (id == END_DOCUMENT_COMMAND) {
                    if (!d.inDocument || d.inPage || d.failed)
                        return E_FAIL;
                    hr = Spool(dev, Lj1005::EndDocument());
                    d.inDocument = false;
                }
                else if (id == SET_COLUMN_COMMAND) {
                    // Full-width scan lines start at the printable origin. No horizontal blank stripping.
                    if (count != 1 || !params)
                        return E_INVALIDARG;
                }
                else if (id == SET_ROW_COMMAND) {
                    if (count != 1 || !params)
                        return E_INVALIDARG;
                    // Unidrv can omit wholly white leading/trailing bands. Preserve their page positions.
                    // DestY is relative to Unidrv's printable cursor origin, not physical paper zero.
                    const auto row = params[0] / (Lj1005::Protocol::RESOLUTION_DPI / d.options.dpi);
                    if (row > d.raster.height) {
                        d.failed = true;
                        return E_FAIL;
                    }
                    d.row = row;
                }
                else
                    return E_NOTIMPL;
                if (FAILED(hr))
                    d.failed = true;
                return hr;
            }
            catch (...) {
                d.failed = true;
                return E_FAIL;
            }
        }

        HRESULT STDMETHODCALLTYPE FilterGraphics(PDEVOBJ dev, PBYTE data, DWORD length) override {
            if (!dev || !dev->pdevOEM || !data)
                return E_POINTER;
            auto& d = *static_cast<Device*>(dev->pdevOEM);
            const auto stride = (d.raster.width + 7) / 8;
            if (!d.inPage || d.failed || d.row >= d.raster.height ||
                (length != stride && length != (stride + SCANLINE_ALIGNMENT_BYTES - 1) / SCANLINE_ALIGNMENT_BYTES *
                                                   SCANLINE_ALIGNMENT_BYTES)) {
                d.failed = true;
                return E_FAIL;
            }
            std::memcpy(d.raster.pixels.data() + std::size_t(d.row++) * stride, data, stride);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE DriverDMS(PVOID, PVOID, DWORD, PDWORD) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE ImageProcessing(PDEVOBJ, PBYTE, PBITMAPINFOHEADER, PBYTE, DWORD, PIPPARAMS,
                                                  PBYTE*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE Compression(PDEVOBJ, PBYTE, PBYTE, DWORD, DWORD, INT*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE HalftonePattern(PDEVOBJ, PBYTE, DWORD, DWORD, DWORD, DWORD, PBYTE, DWORD) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE MemoryUsage(PDEVOBJ, POEMMEMORYUSAGE) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE TTYGetInfo(PDEVOBJ, DWORD, PVOID, DWORD, DWORD*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE DownloadFontHeader(PDEVOBJ, PUNIFONTOBJ, DWORD*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE DownloadCharGlyph(PDEVOBJ, PUNIFONTOBJ, HGLYPH, PDWORD, DWORD*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE TTDownloadMethod(PDEVOBJ, PUNIFONTOBJ, DWORD*) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE OutputCharStr(PDEVOBJ, PUNIFONTOBJ, DWORD, DWORD, PVOID) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE SendFontCmd(PDEVOBJ, PUNIFONTOBJ, PFINVOCATION) override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE TextOutAsBitmap(SURFOBJ*, STROBJ*, FONTOBJ*, CLIPOBJ*, RECTL*, RECTL*, BRUSHOBJ*,
                                                  BRUSHOBJ*, POINTL*, MIX) override {
            return E_NOTIMPL;
        }
    };

    class Factory final : public IClassFactory {
        std::atomic<ULONG> refs{1};

    public:
        Factory() {
            ++objects;
        }

        ~Factory() {
            --objects;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
            if (!out)
                return E_POINTER;
            *out = nullptr;
            if (id != IID_IUnknown && id != IID_IClassFactory)
                return E_NOINTERFACE;
            *out = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }

        ULONG STDMETHODCALLTYPE AddRef() override {
            return ++refs;
        }

        ULONG STDMETHODCALLTYPE Release() override {
            auto n = --refs;
            if (!n)
                delete this;
            return n;
        }

        HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID id, void** out) override {
            if (!out)
                return E_POINTER;
            *out = nullptr;
            if (outer)
                return CLASS_E_NOAGGREGATION;
            auto* instance = new (std::nothrow) Render;
            if (!instance)
                return E_OUTOFMEMORY;
            const auto hr = instance->QueryInterface(id, out);
            instance->Release();
            return hr;
        }

        HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
            if (lock)
                ++locks;
            else
                --locks;
            return S_OK;
        }
    };
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID id, void** out) {
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (clsid != CLSID_OEMRENDER)
        return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) Factory;
    if (!factory)
        return E_OUTOFMEMORY;
    const auto hr = factory->QueryInterface(id, out);
    factory->Release();
    return hr;
}

extern "C" HRESULT __stdcall DllCanUnloadNow() {
    return objects == 0 && locks == 0 ? S_OK : S_FALSE;
}
