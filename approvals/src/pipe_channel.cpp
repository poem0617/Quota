#include "approvals/protocol.h"

#include <iostream>

#ifdef _WIN32
#include <windows.h>
#endif

namespace quota::approvals {

int run_hook_cli(Source source, std::string_view pipe_name, std::uint32_t timeout_ms) {
    (void)source;
    (void)pipe_name;
    (void)timeout_ms;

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

#ifdef _WIN32
    // TODO: Connect to per-user Windows Named Pipe (e.g. \\.\pipe\QuotaMonitor-Approvals-<SID>),
    // send JSON request, wait up to timeout_ms for allow/deny decision, and write hook response to stdout.
    return 0;
#else
    return 0;
#endif
}

}  // namespace quota::approvals
