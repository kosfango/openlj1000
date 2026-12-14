// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
#include "lj1005/usb.hpp"
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <usbprint.h>
#include <algorithm>
#include <cwctype>
#include <stdexcept>

namespace Lj1005 {
    namespace {
        constexpr int MAX_USB_ANCESTOR_DEPTH = 4;

        struct Handle {
            HANDLE value = INVALID_HANDLE_VALUE;

            ~Handle() {
                if (value != INVALID_HANDLE_VALUE && value)
                    CloseHandle(value);
            }

            Handle(const Handle&) = delete;

            explicit Handle(HANDLE h) : value(h) {}
        };

        [[noreturn]]
        void ThrowUsbError(const char* action) {
            throw std::runtime_error(std::string(action) + " (Win32 error " + std::to_string(GetLastError()) + ")");
        }

        bool IsLaserJet1000(std::wstring id) {
            std::transform(id.begin(), id.end(), id.begin(),
                           [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
            return id.find(L"USB\\VID_03F0&PID_0517\\") == 0;
        }

        [[noreturn]] void ThrowUsbReadError(const char* action) {
            const auto code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND || code == ERROR_DEVICE_NOT_CONNECTED ||
                code == ERROR_NOT_READY || code == ERROR_GEN_FAILURE) {
                throw UsbReadUnavailable(std::string(action) + " (Win32 error " + std::to_string(code) + ")");
            }
            SetLastError(code);
            ThrowUsbError(action);
        }
    }

    std::vector<UsbDevice> GetUsbDevices() {
        const auto set =
            SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USBPRINT, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE)
            ThrowUsbError("Enumerating USB printers");

        struct Cleanup {
            HDEVINFO set;

            ~Cleanup() {
                SetupDiDestroyDeviceInfoList(set);
            }
        } cleanup{set};

        std::vector<UsbDevice> devices;
        for (DWORD index = 0;; ++index) {
            SP_DEVICE_INTERFACE_DATA iface{};
            iface.cbSize = sizeof(iface);
            if (!SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_USBPRINT, index, &iface)) {
                if (GetLastError() == ERROR_NO_MORE_ITEMS)
                    break;
                ThrowUsbError("Enumerating USB interface");
            }
            DWORD needed = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &needed, nullptr);
            if (!needed)
                ThrowUsbError("Sizing USB interface");
            std::vector<std::uint8_t> buffer(needed);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
            detail->cbSize = sizeof(*detail);
            SP_DEVINFO_DATA info{};
            info.cbSize = sizeof(info);
            if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, needed, nullptr, &info))
                ThrowUsbError("Reading USB interface");
            DEVINST node = info.DevInst;
            for (int depth = 0; depth < MAX_USB_ANCESTOR_DEPTH; ++depth) {
                wchar_t id[MAX_DEVICE_ID_LEN]{};
                if (CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS && IsLaserJet1000(id)) {
                    devices.push_back({detail->DevicePath, id});
                    break;
                }
                DEVINST parent{};
                if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS)
                    break;
                node = parent;
            }
        }
        return devices;
    }

    Bytes UsbRead(const UsbDevice& device, std::uint32_t timeoutMs) {
        if (!timeoutMs || timeoutMs > Runtime::MAX_USB_READ_TIMEOUT_MS)
            throw std::runtime_error("USB read timeout must be 1..10000 ms");
        Handle file(CreateFileW(device.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
        if (file.value == INVALID_HANDLE_VALUE)
            ThrowUsbReadError("Opening USB status reader");
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event.value)
            ThrowUsbError("Creating USB read event");
        Bytes bytes(Runtime::STATUS_BUFFER_BYTES);
        DWORD received = 0;
        OVERLAPPED op{};
        op.hEvent = event.value;
        if (!ReadFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &received, &op)) {
            if (GetLastError() != ERROR_IO_PENDING)
                ThrowUsbReadError("Reading USB status");
            if (WaitForSingleObject(event.value, timeoutMs) != WAIT_OBJECT_0) {
                CancelIoEx(file.value, &op);
                if (!GetOverlappedResult(file.value, &op, &received, TRUE)) {
                    if (GetLastError() == ERROR_OPERATION_ABORTED)
                        return {};
                    ThrowUsbReadError("Completing cancelled USB status read");
                }
            }
            else if (!GetOverlappedResult(file.value, &op, &received, FALSE))
                ThrowUsbReadError("Completing USB status read");
        }
        if (received > bytes.size())
            throw std::runtime_error("Invalid USB read length");
        bytes.resize(received);
        return bytes;
    }

}

