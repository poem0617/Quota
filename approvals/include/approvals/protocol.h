#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quota::approvals {

inline constexpr std::size_t kMaxPayloadBytes = 64 * 1024;
inline constexpr std::size_t kMaxCommandBytes = 16 * 1024;
inline constexpr std::size_t kMaxQueueSize = 32;
inline constexpr std::uint32_t kDefaultTimeoutMs = 45'000;
inline constexpr std::uint32_t kTestTimeoutMs = 3'500;
inline constexpr std::string_view kDefaultPipeName = R"(\\.\pipe\QuotaMonitor-Approvals)";

enum class Source {
    Codex,
    Claude,
};

struct ApprovalRequest {
    std::string id;
    Source source{Source::Codex};
    std::string tool_name;
    std::string cwd;
    std::string command;
    std::int64_t created_at{0};
};

struct ApprovalDecision {
    std::string id;
    bool allow{false};
};

// Returns true if the UTF-8 string contains Unicode bidirectional override/isolate controls.
bool contains_bidi_control(std::string_view utf8);

// Validates source + tool + command + cwd according to Guide.md safety rules.
bool validate_request(const ApprovalRequest& req, std::string* reason = nullptr);

// Parses "--hook codex" or "--hook claude" source tag.
std::optional<Source> parse_source(std::string_view tag);
std::string_view source_to_string(Source source);

// Builds the JSON hook response written to stdout for Codex/Claude Code PermissionRequest hooks.
std::string format_hook_decision_json(Source source, bool allow);

// In-memory approval queue (never persisted to disk per Guide.md).
class ApprovalQueue {
public:
    explicit ApprovalQueue(std::size_t max_size = kMaxQueueSize) : max_size_(max_size) {}

    bool enqueue(ApprovalRequest req, std::string* reason = nullptr);
    bool resolve(std::string_view id, bool allow, ApprovalDecision* out = nullptr);
    bool remove(std::string_view id);
    std::vector<ApprovalRequest> snapshot() const;
    std::size_t size() const { return items_.size(); }

private:
    std::size_t max_size_;
    std::vector<ApprovalRequest> items_;
};

// Runs the hook subprocess entrypoint ("Quota.exe --hook codex|claude").
// Returns process exit code (0 when handled or safely delegated back to client).
int run_hook_cli(Source source,
                 std::string_view pipe_name = kDefaultPipeName,
                 std::uint32_t timeout_ms = kDefaultTimeoutMs);

}  // namespace quota::approvals
