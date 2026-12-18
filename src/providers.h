#pragma once

#include "ipc_protocol.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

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

struct QuotaAlert {
    ipc::ProviderId provider{ipc::ProviderId::Codex};
    std::string title;
    std::string body;
};

// Manages the 4 quota data sources (matching ui/index.html order):
//   0: Codex (auto-discovers CODEX_HOME / ~/.codex sessions + rate_limits, or explicit snapshot)
//   1: Claude Code (local OTLP 7-day token summary + relay link)
//   2: Antigravity (`agy usage --json`)
//   3: DeepSeek (official API balance via WinHTTP + Windows Credential Manager)
// Also maintains 24-hour rolling hourly trend history (history-v1.json) and low-quota alerts.
class ProviderManager {
public:
    static constexpr double kLowQuotaAlertPercent = 20.0;

    using HttpGetFn = std::function<HttpResponse(std::string_view url, std::string_view bearer_token)>;
    using ExecCommandFn = std::function<CommandResult(std::string_view cmd)>;

    ProviderManager() = default;

    void set_data_dir(std::filesystem::path dir);
    void set_otlp_receiver(const OtlpReceiver* receiver) { otlp_ = receiver; }
    void set_http_get_for_testing(HttpGetFn fn) { http_get_ = std::move(fn); }
    void set_exec_command_for_testing(ExecCommandFn fn) { exec_cmd_ = std::move(fn); }
    void set_codex_snapshot_path(std::string path) { codex_snapshot_path_ = std::move(path); }
    void set_codex_home_for_testing(std::filesystem::path dir) { codex_home_override_ = std::move(dir); }

    void refresh_all();
    void refresh_one(ipc::ProviderId id);

    bool save_deepseek_key(const std::string& api_key);
    bool delete_deepseek_key();
    bool load_deepseek_key();
    bool has_deepseek_key() const { return !deepseek_key_.empty(); }

    // 24h hourly trend persistence & reset (Settings -> "清除记录")
    void load_history();
    void clear_history();

    // Evaluates current metrics for low-quota alerts (<= 20% remaining), deduplicated per reset window.
    std::vector<QuotaAlert> collect_new_alerts(std::int64_t now_sec = 0);

    const std::array<ipc::ProviderState, 4>& states() const { return states_; }

    // Serializes the exact `{ "type": "state", "key": ..., "usage": ..., "data": [...] }`
    // JSON message consumed by ui/index.html `receive(m)`.
    std::string serialize_state_message_json(bool usage_on) const;

    // Pure JSON / session parsers for each external provider (independently testable).
    static bool parse_codex_usage_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);
    static bool parse_codex_sessions_dir(const std::filesystem::path& sessions_dir,
                                         std::int64_t now_sec,
                                         ipc::ProviderState& out);
    static bool parse_antigravity_usage_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);
    static bool parse_deepseek_balance_json(std::string_view json_text, std::int64_t now_sec, ipc::ProviderState& out);

private:
    HttpResponse default_http_get(std::string_view url, std::string_view bearer_token) const;
    CommandResult default_exec_command(std::string_view cmd) const;
    std::filesystem::path resolve_codex_home() const;

    void record_hourly_observations(ipc::ProviderId id, std::int64_t now_sec);
    void populate_hourly_arrays(ipc::ProviderId id, std::int64_t now_sec);
    void save_history() const;

    void refresh_codex(std::int64_t now_sec);
    void refresh_claude(std::int64_t now_sec);
    void refresh_antigravity(std::int64_t now_sec);
    void refresh_deepseek(std::int64_t now_sec);

    std::filesystem::path data_dir_;
    std::filesystem::path codex_home_override_;
    std::array<ipc::ProviderState, 4> states_{};
    // metric_key ("<provider>:<group>:<label>") -> (hour_bucket -> last observed value)
    std::map<std::string, std::map<std::int64_t, double>> hourly_history_;
    std::set<std::string> alerted_windows_;
    const OtlpReceiver* otlp_{nullptr};
    std::string deepseek_key_;
    std::string codex_snapshot_path_;
    HttpGetFn http_get_;
    ExecCommandFn exec_cmd_;
};

}  // namespace quota
