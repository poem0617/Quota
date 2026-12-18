#include "json_mini.h"
#include "otlp_receiver.h"
#include "providers.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace quota;

int main() {
    const std::int64_t now = 1797600000;

    // 1. Codex JSON parser (used_percent -> remaining %, daily capped at 7)
    ipc::ProviderState codex;
    const std::string codex_json = R"({
      "rate_limits": {
        "primary": { "used_percent": 18, "resets_at": 1797610000 },
        "secondary": { "remaining_percent": 62.5, "resets_at": 1798200000 }
      },
      "daily": [
        {"date": "2026-12-10", "tokens": 100},
        {"date": "2026-12-11", "tokens": 200},
        {"date": "2026-12-12", "tokens": 300},
        {"date": "2026-12-13", "tokens": 400},
        {"date": "2026-12-14", "tokens": 500},
        {"date": "2026-12-15", "tokens": 600},
        {"date": "2026-12-16", "tokens": 700},
        {"date": "2026-12-17", "tokens": 800}
      ]
    })";
    assert(ProviderManager::parse_codex_usage_json(codex_json, now, codex));
    assert(codex.metrics.size() == 2);
    assert(std::fabs(codex.metrics[0].value - 82.0) < 1e-6);
    assert(std::fabs(codex.metrics[1].value - 62.5) < 1e-6);
    assert(codex.daily.size() == 7);
    assert(codex.daily.front().date == "2026-12-11");
    assert(codex.daily.back().tokens == 800);

    // 2. Antigravity (`agy usage --json`) parser
    ipc::ProviderState agy;
    const std::string agy_json = R"({
      "models": [
        { "group": "pro", "label": "Gemini Pro", "remainingFraction": 0.75, "reset_at": 1797620000 },
        { "group": "flash", "label": "Gemini Flash", "remaining_percent": 94, "reset": 1797630000 }
      ]
    })";
    assert(ProviderManager::parse_antigravity_usage_json(agy_json, now, agy));
    assert(agy.metrics.size() == 2);
    assert(std::fabs(agy.metrics[0].value - 75.0) < 1e-6);
    assert(std::fabs(agy.metrics[1].value - 94.0) < 1e-6);

    // 3. DeepSeek `/user/balance` parser
    ipc::ProviderState ds;
    const std::string ds_json = R"({
      "is_available": true,
      "balance_infos": [
        { "currency": "CNY", "total_balance": "42.50", "granted_balance": "0.00", "topped_up_balance": "42.50" }
      ]
    })";
    assert(ProviderManager::parse_deepseek_balance_json(ds_json, now, ds));
    assert(ds.metrics.size() == 1);
    assert(ds.metrics[0].unit == "¥");
    assert(std::fabs(ds.metrics[0].value - 42.5) < 1e-6);

    // 4. Full ProviderManager refresh_all() with mocked transports + OtlpReceiver + state JSON serializer
    const auto codex_file = std::filesystem::temp_directory_path() / "quota_codex_test.json";
    {
        std::ofstream out(codex_file, std::ios::trunc);
        out << codex_json;
    }

    OtlpReceiver otlp;
    const std::string key = OtlpReceiver::generate_hex_key();
    otlp.set_key_for_testing(key);
    const std::string otlp_body =
        R"({"resourceMetrics":[{"scopeMetrics":[{"metrics":[{"name":"claude_code.token.usage","sum":{"aggregationTemporality":1,"dataPoints":[{"timeUnixNano":")" +
        std::to_string((now - 10) * 1'000'000'000LL) + R"(","asInt":"5000"}]}}]}]}]})";
    assert(otlp.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, otlp_body, now).http_status == 200);

    ProviderManager pm;
    pm.set_otlp_receiver(&otlp);
    pm.set_codex_snapshot_path(codex_file.string());
    pm.set_exec_command_for_testing([&](std::string_view cmd) -> CommandResult {
        assert(cmd == "agy usage --json");
        return {0, agy_json, ""};
    });
    pm.set_http_get_for_testing([&](std::string_view url, std::string_view bearer) -> HttpResponse {
        assert(url == "https://api.deepseek.com/user/balance");
        assert(bearer == "sk-test-deepseek");
        return {200, ds_json, ""};
    });
    assert(pm.save_deepseek_key("sk-test-deepseek"));
    pm.refresh_all();

    // Verify all 4 provider states populated cleanly
    assert(!pm.states()[0].failed && pm.states()[0].metrics.size() == 2);
    assert(!pm.states()[1].failed && pm.states()[1].daily.size() == 1 && pm.states()[1].daily[0].tokens == 5000);
    assert(!pm.states()[2].failed && pm.states()[2].metrics.size() == 2);
    assert(!pm.states()[3].failed && pm.states()[3].metrics.size() == 1);

    // Verify serialized state message is valid JSON matching ui/index.html schema
    const std::string state_msg = pm.serialize_state_message_json(true);
    json::Value parsed;
    assert(json::parse(state_msg, parsed) && parsed.is_object());
    assert(parsed.find("type")->as_string() == "state");
    assert(parsed.find("key")->as_bool() == true);
    assert(parsed.find("usage")->as_bool() == true);
    assert(parsed.find("data")->as_array().size() == 4);

    // Deleting key clears DeepSeek state
    assert(pm.delete_deepseek_key());
    assert(!pm.has_deepseek_key());
    assert(pm.states()[3].metrics.empty());

    std::error_code ec;
    std::filesystem::remove(codex_file, ec);

    std::cout << "providers_test: all assertions passed\n";
    return 0;
}
