#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace quota::ipc {

// Provider indices matching ui/index.html:
//   0: Codex (ChatGPT 订阅)
//   1: Claude Code (猫肥 AI 中转)
//   2: Antigravity (Google · 模型额度)
//   3: DeepSeek (官方 API)
enum class ProviderId : int {
    Codex = 0,
    ClaudeCode = 1,
    Antigravity = 2,
    DeepSeek = 3,
};

// Host -> UI messages (received by receive(m) in ui/index.html):
//   - optics / glassError : { type, on, epoch, error }
//   - place               : { type, edge, anchor, floating, x, y }
//   - prefs               : { type, wide, used, topmost, alerts, approvalPopups, order, hidden, groups }
//   - usage               : { type, on }
//   - state               : { type, data: ProviderState[4], key: bool, usage: bool }
//   - queue               : { type, queue: ApprovalTicket[], popup: bool, initial?: bool }
//   - approvalCenter      : { type }
//   - decision            : { type, id, ok }
//   - keyInputFocused     : { type }
//   - saved               : { type, ok }
//   - close / settings / detail / drop
//
// UI -> Host messages (sent via send(type, data) in ui/index.html):
//   - ready, region, prefs, drag, drop, edge, menu
//   - optics { enable }, consumed { epoch }
//   - key { value }, focusKeyInput, forget { i }
//   - decision { id, allow }
//   - refresh { i }, external { i }, guide, usage, usageGuide, clear, hide, exit
//
// SharedBuffer (window.chrome.webview sharedbufferreceived):
//   - additionalData: { epoch: number, dims: [[railW, railH], [sheetW, sheetH]] }
//   - raw RGBA8888 pixels concatenated for rail + sheet optical layers.

struct Metric {
    std::string group;
    std::string label;
    double value{0.0};
    std::string unit;          // "%" or currency / count
    std::int64_t reset{0};     // Unix timestamp (seconds), 0 if none
    std::array<std::optional<double>, 24> hourly{};  // 24h rolling hourly observations (index 23 = current hour)
};

struct DailyUsage {
    std::string date;          // YYYY-MM-DD
    std::int64_t tokens{0};
};

struct ProviderState {
    std::vector<Metric> metrics;
    std::vector<DailyUsage> daily;
    std::string account;
    std::int64_t updated{0};
    bool busy{false};
    bool failed{false};
    std::string error;
};

struct UserPrefs {
    bool wide{false};
    bool used{false};
    bool topmost{true};
    bool alerts{true};
    bool approval_popups{true};
    bool autostart{false};
    bool claude_sub_enabled{true};
    bool claude_relay_enabled{true};
    std::vector<int> order{0, 1, 2, 3};
    std::vector<int> hidden{};
    std::vector<std::string> groups{"", "", "", ""};
};

}  // namespace quota::ipc
