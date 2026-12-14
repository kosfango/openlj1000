// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise the installed monitor ABI with a deterministic USB port monitor.
#include <windows.h>
#include <winspool.h>
#include <winsplp.h>
#include <winioctl.h>
#include <usbprint.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
    struct Usb {
        std::string model = "hp LaserJet 1000";
        std::vector<BYTE> image;
        std::vector<BYTE> received;
        bool ready = false;
        bool active = false;
        bool rejectEnd = false;
        unsigned reads = 0;
        unsigned starts = 0, ends = 0, queries = 0;
    };
    BOOL WINAPI Open(HANDLE state, LPWSTR, PHANDLE out) { *out = state; return TRUE; }
    BOOL WINAPI Close(HANDLE) { return TRUE; }
    BOOL WINAPI Start(HANDLE state, LPWSTR, DWORD, DWORD, LPBYTE) {
        auto& usb = *static_cast<Usb*>(state);
        if (usb.active) return FALSE;
        usb.active = true;
        usb.reads = 0;
        ++usb.starts;
        return TRUE;
    }
    BOOL WINAPI End(HANDLE state) {
        auto& usb = *static_cast<Usb*>(state);
        if (!usb.active) return FALSE;
        usb.active = false;
        ++usb.ends;
        return TRUE;
    }
    BOOL WINAPI Identify(HANDLE state, DWORD control, LPWSTR, LPWSTR, DWORD, LPWSTR out, DWORD size, LPDWORD n) {
        auto& usb = *static_cast<Usb*>(state);
        ++usb.queries;
        std::string id = "MFG:Hewlett-Packard;MDL:" + usb.model + ";CMD:ZJS;";
        if (usb.ready) id += "FWVER:20011207;";
        if (control != IOCTL_USBPRINT_GET_1284_ID || size < id.size()+2) return FALSE;
        auto bytes = reinterpret_cast<BYTE*>(out);
        *n = static_cast<DWORD>(id.size()+2);
        bytes[0] = static_cast<BYTE>(*n >> 8);
        bytes[1] = static_cast<BYTE>(*n);
        std::memcpy(bytes+2, id.data(), id.size());
        return TRUE;
    }
    BOOL WINAPI Write(HANDLE state, LPBYTE data, DWORD size, LPDWORD written) {
        auto& usb = *static_cast<Usb*>(state);
        if (!usb.active) return FALSE;
        *written = std::min<DWORD>(size, 733);
        usb.received.insert(usb.received.end(), data, data+*written);
        if (!usb.ready && usb.received == usb.image) usb.ready = true;
        return TRUE;
    }
    BOOL WINAPI Read(HANDLE state, LPBYTE data, DWORD size, LPDWORD count) {
        auto& usb = *static_cast<Usb*>(state);
        std::string stream(usb.received.begin(), usb.received.end());
        const std::string marker = "@PJL JOB NAME=\"";
        const auto pos = stream.rfind(marker);
        if (pos == std::string::npos) return FALSE;
        const auto start = pos + marker.size();
        const auto token = stream.substr(start, stream.find('"', start) - start);
        std::string response;
        if (!usb.reads++)
            response = "@PJL ECHO READY-" + token + "\r\n\f";
        else if (usb.rejectEnd)
            return FALSE;
        else if (usb.reads == 2)
            response = "@PJL USTATUS JOB\r\nEND\r\nNAME=\"old-job\"\r\nPAGES=1\r\n\f";
        else
            response = "@PJL USTATUS JOB\r\nEND\r\nNAME=\"" + token + "\"\r\nPAGES=1\r\n\f";
        if (size < response.size()) return FALSE;
        *count = static_cast<DWORD>(response.size());
        std::memcpy(data, response.data(), *count);
        return TRUE;
    }
    void Require(bool passed, const char* message) { if (!passed) throw std::runtime_error(message); }
}

int wmain(int argc, wchar_t** argv) {
    try {
        Require(argc == 3, "expected monitor DLL and firmware");
        Usb usb;
        std::ifstream file(std::filesystem::path(argv[2]), std::ios::binary);
        usb.image.assign(std::istreambuf_iterator<char>(file), {});
        Require(usb.image.size() == 114233, "firmware file");
        HMODULE module = LoadLibraryW(argv[1]);
        Require(module != nullptr, "load monitor");
        auto init = reinterpret_cast<LPMONITOR2 (WINAPI*)(PMONITORINIT, PHANDLE)>(
            GetProcAddress(module, "InitializePrintMonitor2"));
        Require(init != nullptr, "export");
        MONITORINIT mi{};
        mi.cbSize = sizeof(mi);
        mi.bLocal = TRUE;
        HANDLE monitor{}, port{};
        auto api = init(&mi, &monitor);
        Require(api && monitor, "initialize");
        MONITOR2 lower{};
        lower.cbSize = sizeof(lower);
        lower.pfnOpenPort = Open; lower.pfnClosePort = Close;
        lower.pfnGetPrinterDataFromPort = Identify; lower.pfnReadPort = Read;
        lower.pfnStartDocPort = Start; lower.pfnEndDocPort = End; lower.pfnWritePort = Write;
        wchar_t name[] = L"USB001", printer[] = L"OpenLJ1000";
        Require(api->pfnOpenPortEx(monitor,&usb,name,printer,&port,&lower), "open port");
        DOC_INFO_1W doc{};
        auto start = [&] { return api->pfnStartDocPort(port,printer,1,1,reinterpret_cast<LPBYTE>(&doc)); };
        auto acks = reinterpret_cast<DWORD (WINAPI*)()>(GetProcAddress(module, "TestAcknowledgements"));
        Require(acks != nullptr, "completion test API");
        Require(start() && usb.ready && usb.received.size() == usb.image.size() &&
                std::equal(usb.image.begin(), usb.image.end(), usb.received.begin()), "cold start and partial writes");
        BYTE job[] = {'J','Z','J','Z'};
        DWORD written{};
        Require(api->pfnWritePort(port,job,sizeof(job),&written) && written == sizeof(job), "job write");
        Require(api->pfnEndDocPort(port) && usb.reads == 3 && acks() == 1, "end job after matching status");
        usb.received.clear();
        Require(start() && usb.received.size() < usb.image.size() && api->pfnEndDocPort(port) && acks() == 2, "warm start");
        usb.received.clear();
        Require(start(), "density start");
        const std::string prefix = "\x1b%-12345X@PJL SET DENSITY=63\r\n@PJL ENTER LANGUAGE=ZJS\r\nJZJZ";
        for (BYTE byte : prefix)
            Require(api->pfnWritePort(port, &byte, 1, &written) && written == 1, "fragmented density prefix");
        const std::string wire(usb.received.begin(), usb.received.end());
        Require(wire.find("@PJL SET DENSITY=63\r\n@PJL ECHO READY-") != std::string::npos &&
                wire.find("@PJL ENTER") == wire.rfind("@PJL ENTER") && wire.ends_with("ZJS\r\nJZJZ"),
                "one language switch inside named print job");
        Require(api->pfnEndDocPort(port) && acks() == 3, "density completion");
        usb.rejectEnd = true;
        Require(start() && api->pfnEndDocPort(port) && acks() == 3, "never acknowledge a missing end status");
        usb.received.clear();
        usb.model = "different printer";
        Require(!start() && !usb.active && usb.received.empty(), "wrong model");
        auto queries = usb.queries;
        wchar_t output[] = L"capture.prn";
        doc.pOutputFile = output;
        Require(start() && api->pfnEndDocPort(port) && queries == usb.queries && acks() == 4, "print to file");
        Require(usb.starts == usb.ends && api->pfnClosePort(port), "port cleanup");
        api->pfnShutdown(monitor);
        FreeLibrary(module);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
