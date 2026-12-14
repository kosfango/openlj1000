// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
#include "lj1005/runtime_constants.hpp"
#include <windows.h>
#include <winspool.h>
#include <winsplp.h>
#include <winioctl.h>
#include <usbprint.h>
#include "lj1005/firmware.hpp"
#include "completion_backend.hpp"
#include "lj1005/pjl.hpp"
#include <atomic>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
    struct Error {
        DWORD code;
    };

    void Fail(DWORD code) {
        throw Error{code};
    }

    template <class F> BOOL Protect(F action) noexcept {
        try {
            action();
            return TRUE;
        }
        catch (const Error& error) {
            SetLastError(error.code);
        }
        catch (const std::bad_alloc&) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        }
        catch (const std::exception& error) {
            OutputDebugStringA(error.what());
            SetLastError(ERROR_INVALID_DATA);
        }
        catch (...) {
            SetLastError(ERROR_GEN_FAILURE);
        }
        return FALSE;
    }

    void Checked(BOOL result) {
        if (!result)
            Fail(GetLastError());
    }
    struct Instance {};
    struct Port {
        MONITOR2 lower{};
        HANDLE handle = nullptr;
        std::mutex mutex;
        bool usb = false;
        bool active = false;
        bool failed = false;
        std::wstring name;
        std::string token;
        std::unique_ptr<Lj1005::CompletionBackend> completion;
    };

    bool IsUsbPort(std::wstring_view name) {
        return name.starts_with(L"USB") && name.size() > 3 &&
               std::all_of(name.begin() + 3, name.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
    }
    Port& GetPort(HANDLE handle) {
        if (!handle)
            Fail(ERROR_INVALID_HANDLE);
        return *static_cast<Port*>(handle);
    }

    std::string Identify(Port& p) {
        if (!p.lower.pfnGetPrinterDataFromPort)
            Fail(ERROR_NOT_SUPPORTED);
        std::array<unsigned char, Lj1005::Runtime::DEVICE_ID_BUFFER_BYTES> bytes{};
        DWORD returned = 0;
        Checked(p.lower.pfnGetPrinterDataFromPort(
            p.handle, IOCTL_USBPRINT_GET_1284_ID, nullptr, nullptr, 0,
            reinterpret_cast<LPWSTR>(bytes.data()), static_cast<DWORD>(bytes.size()), &returned));
        const std::size_t prefix = Lj1005::Runtime::USB_DEVICE_ID_PREFIX_BYTES;
        if (returned <= prefix || returned > bytes.size())
            Fail(ERROR_INVALID_DATA);
        const auto first = bytes.begin() + prefix, last = std::find(first, bytes.begin() + returned, 0);
        return std::string(first, last);
    }

    Lj1005::Bytes LoadFirmware() {
        const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(1), RT_RCDATA);
        if (!resource)
            Fail(ERROR_RESOURCE_DATA_NOT_FOUND);
        const auto bytes = SizeofResource(module, resource);
        const auto data = static_cast<const BYTE*>(LockResource(LoadResource(module, resource)));
        if (!data || bytes != 114233)
            Fail(ERROR_INVALID_DATA);
        return {data, data + bytes};
    }
    void WriteAll(Port& p, std::span<const std::uint8_t> data) {
        for (std::size_t position = 0; position < data.size();) {
            const auto size = static_cast<DWORD>(
                std::min<std::size_t>(4096, data.size() - position));
            DWORD written = 0;
            Checked(p.lower.pfnWritePort(p.handle, const_cast<LPBYTE>(data.data() + position), size, &written));
            if (!written || written > size)
                Fail(ERROR_WRITE_FAULT);
            position += written;
        }
    }

    void WriteCommand(Port& p, const std::string& command) {
        WriteAll(p, {reinterpret_cast<const BYTE*>(command.data()), command.size()});
    }

    bool WaitForStatus(Port& p, bool setup) {
        using namespace Lj1005::Runtime;
        Lj1005::PjlJobStatus status(p.token);
        const auto deadline = GetTickCount64() + (setup ? SETUP_ECHO_TIMEOUT_MS : COMPLETION_TIMEOUT_MS);
        while (GetTickCount64() < deadline) {
            if (p.completion->IsCancelled())
                return false;
            const auto bytes = p.completion->Read();
            status.Feed(bytes);
            if (setup && status.IsSetupReady())
                return true;
            if (!setup && status.GetCompletion())
                return !status.GetCompletion()->cancelled;
            if (bytes.empty())
                Sleep(COMPLETION_POLL_MS);
        }
        return false;
    }

    BOOL WINAPI OpenPortEx(HANDLE instance, HANDLE lowerInstance, LPWSTR name, LPWSTR, PHANDLE out, MONITOR2* lower) {
        if (out)
            *out = nullptr;
        return Protect([&] {
            if (!instance || !name || !out || !lower || lower->cbSize < MONITOR2_SIZE_WIN2K)
                Fail(ERROR_INVALID_PARAMETER);
            auto p = std::make_unique<Port>();
            std::memcpy(&p->lower, lower, std::min<std::size_t>(lower->cbSize, sizeof(MONITOR2)));
            if (!p->lower.pfnOpenPort || !p->lower.pfnStartDocPort || !p->lower.pfnWritePort ||
                !p->lower.pfnEndDocPort || !p->lower.pfnClosePort)
                Fail(ERROR_INVALID_PRINT_MONITOR);
            p->name = name;
            p->usb = IsUsbPort(name);
            if (!p->usb && std::wstring_view(name) != L"FILE:")
                Fail(ERROR_UNKNOWN_PORT);
            if (p->usb && !p->lower.pfnGetPrinterDataFromPort)
                Fail(ERROR_INVALID_PRINT_MONITOR);
            Checked(p->lower.pfnOpenPort(lowerInstance, name, &p->handle));
            *out = p.release();
        });
    }

    BOOL WINAPI StartDocPort(HANDLE handle, LPWSTR printer, DWORD job, DWORD level, LPBYTE info) {
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (p.active)
                Fail(ERROR_BUSY);
            if (level != 1 || !info)
                Fail(ERROR_INVALID_LEVEL);
            Checked(p.lower.pfnStartDocPort(p.handle, printer, job, level, info));
            try {
                const auto* doc = reinterpret_cast<DOC_INFO_1W*>(info);
                const bool physical = p.usb && (!doc->pOutputFile || !*doc->pOutputFile);
                p.failed = false;
                p.token.clear();
                p.completion = Lj1005::CreateCompletionBackend(physical ? p.name : L"FILE:", p.handle, p.lower, printer, job);
                if (physical) {
                    Lj1005::EnsureFirmware({[&] { return Identify(p); }, LoadFirmware,
                                            [&](auto bytes) { WriteAll(p, bytes); },
                                            [] { Sleep(Lj1005::Runtime::FIRMWARE_POLL_MS); }});
                    static std::atomic<unsigned long long> sequence{0};
                    p.token = "ol1000-" + std::to_string(job) + "-" + std::to_string(GetTickCount64()) +
                              "-" + std::to_string(++sequence);
                    WriteCommand(p, Lj1005::PjlBeginJob(p.token));
                    if (!WaitForStatus(p, true))
                        Fail(ERROR_TIMEOUT);
                }
                p.active = true;
            }
            catch (...) {
                p.completion.reset();
                p.lower.pfnEndDocPort(p.handle);
                throw;
            }
        });
    }

    BOOL WINAPI WritePort(HANDLE handle, LPBYTE bytes, DWORD size, LPDWORD written) {
        if (written)
            *written = 0;
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (!p.active || !written || (!bytes && size))
                Fail(ERROR_INVALID_PARAMETER);
            if (p.failed)
                Fail(ERROR_WRITE_FAULT);
            if (!p.lower.pfnWritePort(p.handle, bytes, size, written)) {
                p.failed = true;
                Fail(GetLastError());
            }
            if (*written > size || (size && !*written)) {
                p.failed = true;
                Fail(ERROR_WRITE_FAULT);
            }
        });
    }
    BOOL WINAPI EndDocPort(HANDLE handle) {
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (!p.active)
                Fail(ERROR_INVALID_PRINTER_STATE);
            p.active = false;
            bool finished = !p.failed;
            if (finished && !p.token.empty()) {
                // A status failure after submission must not replay the document.
                finished = false;
                try {
                    WriteCommand(p, Lj1005::PjlEndJob(p.token));
                    finished = WaitForStatus(p, false);
                } catch (const std::exception& e) {
                    OutputDebugStringA(e.what());
                } catch (const Error&) {
                    OutputDebugStringA("OpenLJ1000: USB job completion unavailable");
                }
            }
            auto completion = std::move(p.completion);
            Checked(p.lower.pfnEndDocPort(p.handle));
            if (finished)
                completion->Acknowledge();
        });
    }
    BOOL WINAPI ClosePort(HANDLE handle) {
        return Protect([&] {
            auto& p = GetPort(handle);
            // Spooler closes only after its outstanding calls on this handle have returned.
            if (p.active)
                p.lower.pfnEndDocPort(p.handle);
            const BOOL result = p.lower.pfnClosePort(p.handle);
            const DWORD error = GetLastError();
            delete &p;
            if (!result)
                Fail(error);
        });
    }

    BOOL WINAPI ReadPort(HANDLE handle, LPBYTE bytes, DWORD size, LPDWORD read) {
        if (read)
            *read = 0;
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (!p.lower.pfnReadPort)
                Fail(ERROR_NOT_SUPPORTED);
            Checked(p.lower.pfnReadPort(p.handle, bytes, size, read));
        });
    }

    BOOL WINAPI GetDataFromPort(HANDLE handle, DWORD control, LPWSTR value, LPWSTR input, DWORD inputSize,
                                LPWSTR output, DWORD outputSize, LPDWORD returned) {
        if (returned)
            *returned = 0;
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (!p.lower.pfnGetPrinterDataFromPort)
                Fail(ERROR_NOT_SUPPORTED);
            Checked(p.lower.pfnGetPrinterDataFromPort(p.handle, control, value, input, inputSize, output, outputSize,
                                                      returned));
        });
    }

    BOOL WINAPI SetPortTimeouts(HANDLE handle, LPCOMMTIMEOUTS values, DWORD reserved) {
        return Protect([&] {
            auto& p = GetPort(handle);
            std::lock_guard lock(p.mutex);
            if (!p.lower.pfnSetPortTimeOuts)
                Fail(ERROR_NOT_SUPPORTED);
            Checked(p.lower.pfnSetPortTimeOuts(p.handle, values, reserved));
        });
    }

    void WINAPI Shutdown(HANDLE instance) {
        delete static_cast<Instance*>(instance);
    }

    DWORD WINAPI SendRecvBidiData(HANDLE handle, DWORD access, LPCWSTR action, PBIDI_REQUEST_CONTAINER request,
                                  PBIDI_RESPONSE_CONTAINER* response) {
        if (response)
            *response = nullptr;
        DWORD result = ERROR_BIDI_NOT_SUPPORTED;
        if (!Protect([&] {
                auto& p = GetPort(handle);
                std::lock_guard lock(p.mutex);
                if (!response)
                    Fail(ERROR_INVALID_PARAMETER);
                if (p.lower.pfnSendRecvBidiDataFromPort)
                    result = p.lower.pfnSendRecvBidiDataFromPort(p.handle, access, action, request, response);
            }))
            return GetLastError();
        return result;
    }

    MONITOR2 table = [] {
        MONITOR2 t{};
        t.cbSize = sizeof(t);
        t.pfnOpenPortEx = OpenPortEx;
        t.pfnStartDocPort = StartDocPort;
        t.pfnWritePort = WritePort;
        t.pfnReadPort = ReadPort;
        t.pfnEndDocPort = EndDocPort;
        t.pfnClosePort = ClosePort;
        t.pfnGetPrinterDataFromPort = GetDataFromPort;
        t.pfnSetPortTimeOuts = SetPortTimeouts;
        t.pfnShutdown = Shutdown;
        t.pfnSendRecvBidiDataFromPort = SendRecvBidiData;
        return t;
    }();
}

extern "C" LPMONITOR2 WINAPI InitializePrintMonitor2(PMONITORINIT init, PHANDLE out) {
    if (out)
        *out = nullptr;
    if (!init || init->cbSize < sizeof(MONITORINIT) || !out || !init->bLocal) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    if (!Protect([&] { *out = new Instance; }))
        return nullptr;
    return &table;
}


