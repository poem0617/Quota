#pragma once

#include "ipc_protocol.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace quota {

class OtlpReceiver;

struct HttpResponse {
    int status{0};
    std::string body;
    std::string error;
};

struct CommandResult {
    int exit_code{-1};
    std::string stdout_text;
    std::string error;
};

// Manages the 4 quota data sources (matching ui/index.html order):
//   0: Codex (local official client login)
//   1: Claude Code (local OTLP 7-day token summary + relay link)
//   2: Antigravity (`agy usage --json`)
//   3: DeepSeek (official API balance via WinHTTP + Windows Credential Manager)
class ProviderManager {
public:
    using HttpGetFn = std::function<HttpResponse(std::string_view url, std::string_view bearer_token)>;
    using ExecCommandFn = std::function<CommandResult(std::string_view cmd)>;

    ProviderManager() = default;

    void set_otlp_receiver(const OtlpReceiver* receiver) { otlp_ = receiver; }
    void set_http_get_for_testing(HttpGetFn fn) { http_get_ = std::move(fn); }
    void set_exec_command_for_testing(ExecCommandFn fn) { exec_cmd_ = std::move(fn); }
    void set_codex_snapshot_path(std::string path) { codex_snapshot_path_ = std::move(path); }

    void refresh_all();
    void refresh_one(ipc::ProviderId id);

    bool save_deepseek_key(const std::string& api_key);
    bool delete_deepseek_key();
    bool load_deepseek_key();
    bool has_deepseek_key() const { return !deepseek_key_.empty(); }

    const std::array<ipc::ProviderState, 4>& states() const { return states_; }

    // Serializes the exact `{ "type": "state", "key": ..., "usage": ..., "data": [...] }`
    // JSON message consumed by ui/index.html `receive(m)`.
    std::string serialize_state_message_json(bool usage_on) const;

    // Pure JSON parsers for each external provider (independently testable).
    static bool parse_codex_usage_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);
    static bool parse_antigravity_usage_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);
    static bool parse_deepseek_balance_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);

private:
    HttpResponse default_http_get(std::string_view url, std::string_view bearer_token) const;
    CommandResult default_exec_command(std::string_view cmd) const;

    void refresh_codex(std::int64_t now_sec);
    void refresh_claude(std::int64_t now_sec);
    void refresh_antigravity(std::int64_t now_sec);
    void refresh_deepseek(std::int64_t now_sec);

    std::array<ipc::ProviderState, 4> states_{};
    const OtlpReceiver* otlp_{nullptr};
    std::string deepseek_key_;
    std::string codex_snapshot_path_;
    HttpGetFn http_get_;
    ExecCommandFn exec_cmd_;
};

}  // namespace quota
