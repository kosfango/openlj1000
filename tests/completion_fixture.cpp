// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
// Linked only into the test fixture DLL, never the installed monitor.
#include "../driver/completion_backend.hpp"
#include "lj1005/usb.hpp"
#include <stdexcept>


namespace {
    DWORD acknowledgements = 0;

    class Fixture final : public Lj1005::CompletionBackend {
        HANDLE handle_;
        MONITOR2 lower_;

    public:
        Fixture(HANDLE handle, const MONITOR2& lower) : handle_(handle), lower_(lower) {}

        Lj1005::Bytes Read() override {
            Lj1005::Bytes bytes(Lj1005::Runtime::STATUS_BUFFER_BYTES);
            DWORD count = 0;
            if (!lower_.pfnReadPort ||
                !lower_.pfnReadPort(handle_, bytes.data(), static_cast<DWORD>(bytes.size()), &count))
                throw std::runtime_error("Fixture read failed");
            bytes.resize(count);
            return bytes;
        }

        bool IsCancelled() override {
            return false;
        }

        void Acknowledge() override {
            ++acknowledgements;
        }
    };
}

extern "C" __declspec(dllexport) DWORD WINAPI TestAcknowledgements() {
    return acknowledgements;
}

namespace Lj1005 {
    std::unique_ptr<CompletionBackend> CreateCompletionBackend(std::wstring_view, HANDLE handle, const MONITOR2& lower,
                                                               LPWSTR, DWORD) {
        return std::make_unique<Fixture>(handle, lower);
    }
}
