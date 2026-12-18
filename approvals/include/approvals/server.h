#pragma once

#include "approvals/protocol.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace quota::approvals {

// Parses raw hook stdin JSON (Codex or Claude Code PermissionRequest) into an ApprovalRequest.
// Returns std::nullopt if the payload is malformed, unsupported, or fails safety validation.
std::optional<ApprovalRequest> parse_hook_payload(Source source,
                                                  std::string_view id,
                                                  std::string_view json_payload,
                                                  std::int64_t now_sec = 0);

// Serializes the exact `{ "type": "queue", "popup": ..., "queue": [...] }` JSON message
// expected by ui/index.html `receive(m)`.
std::string serialize_queue_message_json(const std::vector<ApprovalRequest>& queue,
                                         bool popup,
                                         bool initial = false);

// Desktop-side Named Pipe server for `Quota.exe --hook codex|claude`.
// Holds each pending hook connection open until resolve() is called or timeout elapses.
class ApprovalServer {
public:
    using QueueChangedCallback = std::function<void(const std::vector<ApprovalRequest>&, bool popup)>;

    ApprovalServer() = default;
    ~ApprovalServer() { stop(); }

    ApprovalServer(const ApprovalServer&) = delete;
    ApprovalServer& operator=(const ApprovalServer&) = delete;

    void set_on_queue_changed(QueueChangedCallback cb);

    bool start(std::string_view pipe_name = kDefaultPipeName);
    void stop();
    bool is_running() const { return running_.load(); }

    // Sends allow/deny back to the waiting hook client and removes the request from the queue.
    bool resolve(std::string_view id, bool allow);

    std::vector<ApprovalRequest> snapshot() const;

private:
    void accept_loop();
    void handle_client(std::intptr_t pipe_handle);

    mutable std::mutex mu_;
    ApprovalQueue queue_{kMaxQueueSize};
    std::unordered_map<std::string, std::intptr_t> pending_pipes_;
    QueueChangedCallback on_changed_;
    std::string pipe_name_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> next_id_{1};
    std::thread accept_thread_;
};

}  // namespace quota::approvals
