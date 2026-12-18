#include "approvals/protocol.h"

#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace quota::approvals {

std::string format_hook_decision_json(Source source, bool allow) {
    const char* behavior = allow ? "allow" : "deny";
    if (source == Source::Claude) {
        return std::string(R"({"hookSpecificOutput":{"hookEventName":"PermissionRequest","decision":{"behavior":")") +
               behavior + R"("}}})";
    }
    return std::string(R"({"decision":")") + behavior + R"("})";
}

int run_hook_cli(Source source, std::string_view pipe_name, std::uint32_t timeout_ms) {
    // Read stdin payload up to kMaxPayloadBytes.
    // If the desktop host is not running, pipe connection fails, or timeout elapses,
    // exit cleanly without emitting an approval decision so the original client handles it.
    std::string payload;
    payload.reserve(4096);
    char buf[4096];
    while (std::cin.read(buf, sizeof(buf)) || std::cin.gcount() > 0) {
        const auto n = static_cast<std::size_t>(std::cin.gcount());
        if (payload.size() + n > kMaxPayloadBytes) {
            return 0;  // Delegate oversized payload back to client.
        }
        payload.append(buf, n);
    }

    if (payload.empty()) return 0;

    if (contains_bidi_control(payload)) {
        return 0;  // Reject bidi control sequences back to client.
    }

#ifdef _WIN32
    const std::string target_pipe = pipe_name.empty() ? std::string(kDefaultPipeName) : std::string(pipe_name);
    std::wstring wpipe(target_pipe.begin(), target_pipe.end());

    if (!WaitNamedPipeW(wpipe.c_str(), 1500)) {
        return 0;  // Desktop host not running -> fall back to client prompt.
    }

    HANDLE hPipe = CreateFileW(
        wpipe.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED,
        nullptr);
    if (hPipe == INVALID_HANDLE_VALUE) {
        return 0;
    }

    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(hPipe, &mode, nullptr, nullptr);

    // Frame: "<source>\n<payload>\n"
    const std::string wire = std::string(source_to_string(source)) + "\n" + payload + "\n";

    OVERLAPPED ov_write{};
    ov_write.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    BOOL ok = WriteFile(hPipe, wire.data(), static_cast<DWORD>(wire.size()), &written, &ov_write);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov_write.hEvent, 3000) == WAIT_OBJECT_0) {
            ok = GetOverlappedResult(hPipe, &ov_write, &written, FALSE);
        } else {
            CancelIoEx(hPipe, &ov_write);
            ok = FALSE;
        }
    }
    CloseHandle(ov_write.hEvent);

    if (!ok || written != wire.size()) {
        CloseHandle(hPipe);
        return 0;
    }

    // Wait up to timeout_ms (default 45s) for single-byte or line decision ("allow" / "deny").
    char resp[64]{};
    OVERLAPPED ov_read{};
    ov_read.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD read_bytes = 0;
    ok = ReadFile(hPipe, resp, sizeof(resp) - 1, &read_bytes, &ov_read);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov_read.hEvent, timeout_ms) == WAIT_OBJECT_0) {
            ok = GetOverlappedResult(hPipe, &ov_read, &read_bytes, FALSE);
        } else {
            CancelIoEx(hPipe, &ov_read);
            ok = FALSE;
        }
    }
    CloseHandle(ov_read.hEvent);
    CloseHandle(hPipe);

    if (!ok || read_bytes == 0) {
        return 0;  // Timed out or host closed without deciding -> let client handle.
    }

    const std::string reply(resp, read_bytes);
    if (reply.rfind("allow", 0) == 0) {
        std::cout << format_hook_decision_json(source, true) << "\n";
    } else if (reply.rfind("deny", 0) == 0) {
        std::cout << format_hook_decision_json(source, false) << "\n";
    }
    return 0;
#else
    (void)source;
    (void)pipe_name;
    (void)timeout_ms;
    return 0;
#endif
}

}  // namespace quota::approvals
