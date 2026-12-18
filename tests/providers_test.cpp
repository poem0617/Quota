#include "json_mini.h"
#include "otlp_receiver.h"
#include "providers.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(expr)                                                                     \
    do {                                                                                \
        if (!(expr)) {                                                                  \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": "      \
                      << #expr << "\n";                                                 \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)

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
    CHECK(ProviderManager::parse_codex_usage_json(codex_json, now, codex));
    CHECK(codex.metrics.size() == 2);
    CHECK(std::fabs(codex.metrics[0].value - 82.0) < 1e-6);
    CHECK(std::fabs(codex.metrics[1].value - 62.5) < 1e-6);
    CHECK(codex.daily.size() == 7);
    CHECK(codex.daily.front().date == "2026-12-11");
    CHECK(codex.daily.back().tokens == 800);

    // 2. Antigravity (`agy usage --json`) parser
    ipc::ProviderState agy;
    const std::string agy_json = R"({
      "models": [
        { "group": "pro", "label": "Gemini Pro", "remainingFraction": 0.75, "reset_at": 1797620000 },
        { "group": "flash", "label": "Gemini Flash", "remaining_percent": 94, "reset": 1797630000 }
      ]
    })";
    CHECK(ProviderManager::parse_antigravity_usage_json(agy_json, now, agy));
    CHECK(agy.metrics.size() == 2);
    CHECK(std::fabs(agy.metrics[0].value - 75.0) < 1e-6);
    CHECK(std::fabs(agy.metrics[1].value - 94.0) < 1e-6);

    // 3. DeepSeek `/user/balance` parser
    ipc::ProviderState ds;
    const std::string ds_json = R"({
      "is_available": true,
      "balance_infos": [
        { "currency": "CNY", "total_balance": "42.50", "granted_balance": "0.00", "topped_up_balance": "42.50" }
      ]
    })";
    CHECK(ProviderManager::parse_deepseek_balance_json(ds_json, now, ds));
    CHECK(ds.metrics.size() == 1);
    CHECK(ds.metrics[0].unit == "¥");
    CHECK(std::fabs(ds.metrics[0].value - 42.5) < 1e-6);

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
    CHECK(otlp.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, otlp_body, now).http_status == 200);

    ProviderManager pm;
    pm.set_otlp_receiver(&otlp);
    pm.set_codex_snapshot_path(codex_file.string());
    pm.set_exec_command_for_testing([&](std::string_view cmd) -> CommandResult {
        CHECK(cmd == "agy usage --json");
        return {0, agy_json, ""};
    });
    pm.set_http_get_for_testing([&](std::string_view url, std::string_view bearer) -> HttpResponse {
        CHECK(url == "https://api.deepseek.com/user/balance");
        CHECK(bearer == "sk-test-deepseek");
        return {200, ds_json, ""};
    });
    CHECK(pm.save_deepseek_key("sk-test-deepseek"));
    pm.refresh_all();

    // Verify all 4 provider states populated cleanly
    CHECK(!pm.states()[0].failed && pm.states()[0].metrics.size() == 2);
    CHECK(!pm.states()[1].failed && pm.states()[1].daily.size() == 1 && pm.states()[1].daily[0].tokens == 5000);
    CHECK(!pm.states()[2].failed && pm.states()[2].metrics.size() == 2);
    CHECK(!pm.states()[3].failed && pm.states()[3].metrics.size() == 1);

    // Verify serialized state message is valid JSON matching ui/index.html schema (including 24-slot hourly)
    const std::string state_msg = pm.serialize_state_message_json(true);
    json::Value parsed;
    CHECK(json::parse(state_msg, parsed) && parsed.is_object());
    CHECK(parsed.find("type")->as_string() == "state");
    CHECK(parsed.find("key")->as_bool() == true);
    CHECK(parsed.find("usage")->as_bool() == true);
    CHECK(parsed.find("data")->as_array().size() == 4);
    const auto& ds_metrics = parsed.find("data")->as_array()[3].find("metrics")->as_array();
    CHECK(ds_metrics[0].find("hourly")->as_array().size() == 24);
    CHECK(std::fabs(ds_metrics[0].find("hourly")->as_array()[23].as_number() - 42.5) < 1e-6);

    // 5. Codex ~/.codex/sessions/*.jsonl auto-discovery (5h + 7d in same group!) + low-quota alert deduplication
    const auto codex_dir = std::filesystem::temp_directory_path() / "quota_codex_home_test";
    const auto sessions_dir = codex_dir / "sessions" / "2026" / "12" / "18";
    std::error_code ec;
    std::filesystem::remove_all(codex_dir, ec);
    std::filesystem::create_directories(sessions_dir, ec);
    {
        std::ofstream out(sessions_dir / "rollout-1.jsonl", std::ios::trunc);
        out << R"({"timestamp":"2026-12-18T14:00:00Z","payload":{"rate_limits":{"primary":{"used_percent":85,"resets_at":1797615000},"secondary":{"used_percent":30,"resets_at":1798200000}},"info":{"total_token_usage":{"total_tokens":4321}}}})" << "\n";
    }

    ProviderManager pm2;
    pm2.set_data_dir(codex_dir);
    pm2.set_codex_home_for_testing(codex_dir);
    pm2.refresh_one(ipc::ProviderId::Codex);
    CHECK(!pm2.states()[0].failed);
    CHECK(pm2.states()[0].metrics.size() == 2);
    CHECK(pm2.states()[0].metrics[0].group == pm2.states()[0].metrics[1].group);  // Both 5h & 7d in same group!
    CHECK(std::fabs(pm2.states()[0].metrics[0].value - 15.0) < 1e-6);  // 100 - 85 = 15% remaining
    CHECK(std::fabs(pm2.states()[0].metrics[1].value - 70.0) < 1e-6);  // 100 - 30 = 70% weekly remaining
    CHECK(pm2.states()[0].daily.size() == 1 && pm2.states()[0].daily[0].tokens == 4321);
    CHECK(std::filesystem::exists(codex_dir / "history-v1.json"));

    // 6. Aliyun 300元 student cash coupon + account balance via BSS OpenAPI
    ProviderManager pm_ali;
    pm_ali.set_http_get_for_testing([&](std::string_view url, std::string_view) -> HttpResponse {
        CHECK(url.find("https://business.aliyuncs.com/?") == 0);
        CHECK(url.find("Signature=") != std::string_view::npos);
        if (url.find("Action=QueryCashCoupons") != std::string_view::npos) {
            return {200, R"({"Code":"Success","Data":{"CashCoupon":[{"Balance":"268.50","Status":"Available"}]}})", ""};
        }
        return {200, R"({"Code":"Success","Data":{"AvailableAmount":"12.30","Currency":"CNY"}})", ""};
    });
    CHECK(pm_ali.save_deepseek_key("LTAI5tTestKeyId:TestSecretValue123"));
    pm_ali.refresh_one(ipc::ProviderId::DeepSeek);
    CHECK(!pm_ali.states()[3].failed);
    CHECK(pm_ali.states()[3].metrics.size() == 2);
    CHECK(std::fabs(pm_ali.states()[3].metrics[0].value - 268.5) < 1e-6);
    CHECK(pm_ali.states()[3].metrics[0].unit == "¥");
    CHECK(std::fabs(pm_ali.states()[3].metrics[1].value - 12.3) < 1e-6);

    // 7. Claude relay billing (/v1/dashboard/billing/subscription + usage)
    ProviderManager pm_relay;
    pm_relay.set_http_get_for_testing([&](std::string_view url, std::string_view bearer) -> HttpResponse {
        CHECK(bearer == "sk-relay-test");
        if (url.find("/v1/dashboard/billing/subscription") != std::string_view::npos) {
            return {200, R"({"hard_limit_usd": 50.0})", ""};
        }
        return {200, R"({"total_usage": 1250})", ""};  // $12.50 used -> $37.50 remaining
    });
    CHECK(pm_relay.save_claude_relay("https://relay.example.com/", "sk-relay-test"));
    pm_relay.refresh_one(ipc::ProviderId::ClaudeCode);
    CHECK(!pm_relay.states()[1].failed);
    CHECK(pm_relay.states()[1].metrics.size() == 2);
    CHECK(std::fabs(pm_relay.states()[1].metrics[0].value - 37.5) < 1e-6);
    CHECK(std::fabs(pm_relay.states()[1].metrics[1].value - 12.5) < 1e-6);

    // Low-quota alert fires once for <= 20% remaining, then deduplicates
    const auto alerts1 = pm2.collect_new_alerts(now);
    CHECK(alerts1.size() == 1);
    CHECK(alerts1[0].provider == ipc::ProviderId::Codex);
    const auto alerts2 = pm2.collect_new_alerts(now);
    CHECK(alerts2.empty());

    pm2.clear_history();
    CHECK(!std::filesystem::exists(codex_dir / "history-v1.json"));

    // Deleting key clears DeepSeek state
    CHECK(pm.delete_deepseek_key());
    CHECK(!pm.has_deepseek_key());
    CHECK(pm.states()[3].metrics.empty());

    // 8. Modern `agy usage --json` (command.data.groups[].buckets[] + ISO-8601 reset_time)
    ipc::ProviderState agy_modern;
    const std::string agy_modern_json = R"({
      "status": "SUCCESS",
      "command": {
        "name": "usage",
        "data": {
          "groups": [
            {
              "name": "Gemini Models",
              "buckets": [
                {"id": "gemini-weekly", "name": "Weekly Limit Remaining", "window": "weekly", "remaining_fraction": 0.6825, "reset_time": "2026-12-21T14:13:11Z"},
                {"id": "gemini-5h", "name": "Five Hour Limit Remaining", "window": "5h", "remaining_fraction": 0.7014, "reset_time": "2026-12-18T20:04:22Z"}
              ]
            },
            {
              "name": "Claude and GPT models",
              "buckets": [
                {"id": "3p-5h", "name": "Five Hour Limit Remaining", "window": "5h", "remaining_fraction": 1}
              ]
            }
          ]
        }
      }
    })";
    CHECK(ProviderManager::parse_antigravity_usage_json(agy_modern_json, now, agy_modern));
    CHECK(agy_modern.metrics.size() == 3);
    CHECK(agy_modern.metrics[0].group == "Gemini Models");
    CHECK(std::fabs(agy_modern.metrics[0].value - 68.25) < 1e-3);
    CHECK(agy_modern.metrics[0].reset > 1797600000);
    CHECK(agy_modern.metrics[2].group == "Claude and GPT models");
    CHECK(std::fabs(agy_modern.metrics[2].value - 100.0) < 1e-6);

    // 9. Codex wham/usage JSON parser
    ipc::ProviderState wham;
    const std::string wham_json = R"({
      "email": "user@example.com",
      "plan_type": "plus",
      "rate_limit": {
        "primary_window": {"used_percent": 12, "limit_window_seconds": 18000, "reset_at": 1797620000},
        "secondary_window": {"used_percent": 35, "limit_window_seconds": 604800, "reset_at": 1798200000}
      }
    })";
    CHECK(ProviderManager::parse_codex_wham_usage_json(wham_json, now, wham));
    CHECK(wham.account == "user@example.com · plus");
    CHECK(wham.metrics.size() == 2);
    CHECK(std::fabs(wham.metrics[0].value - 88.0) < 1e-6);
    CHECK(std::fabs(wham.metrics[1].value - 65.0) < 1e-6);

    // 10. Multi-key DeepSeek + Aliyun shown together, partial failure does not hide working keys
    ProviderManager pm_multi;
    pm_multi.set_http_get_for_testing([&](std::string_view url, std::string_view bearer) -> HttpResponse {
        if (url.find("business.aliyuncs.com") != std::string_view::npos) {
            if (url.find("Action=QueryCashCoupons") != std::string_view::npos) {
                return {200, R"({"Code":"Success","Data":{"CashCoupon":[{"Balance":"299.00","Status":"Available"}]}})", ""};
            }
            return {200, R"({"Code":"Success","Data":{"AvailableAmount":"0.00","Currency":"CNY"}})", ""};
        }
        if (bearer == "sk-good-ds") {
            return {200, ds_json, ""};
        }
        return {401, "", ""};
    });
    CHECK(pm_multi.add_deepseek_account("主号", "deepseek", "sk-good-ds"));
    CHECK(pm_multi.add_deepseek_account("学生券", "aliyun", "LTAI5tGoodId:GoodSecret"));
    CHECK(pm_multi.add_deepseek_account("坏密钥", "deepseek", "sk-bad-key"));
    pm_multi.refresh_one(ipc::ProviderId::DeepSeek);
    CHECK(!pm_multi.states()[3].failed);
    CHECK(pm_multi.states()[3].metrics.size() == 3);  // 1 DeepSeek + 2 Aliyun metrics all shown together
    CHECK(!pm_multi.states()[3].error.empty());       // Partial failure recorded as note

    // 11. Claude official subscription + relay enabled simultaneously
    ProviderManager pm_claude_both;
    pm_claude_both.set_claude_sources(true, true);
    pm_claude_both.set_http_get_for_testing([&](std::string_view url, std::string_view bearer) -> HttpResponse {
        if (url.find("api.anthropic.com/api/oauth/usage") != std::string_view::npos) {
            CHECK(bearer == "oauth-token-123");
            return {200,
                    R"({"five_hour":{"utilization":25.0,"resets_at":"2026-12-19T05:00:00Z"},"seven_day":{"utilization":40.0,"resets_at":"2026-12-25T00:00:00Z"}})",
                    ""};
        }
        if (url.find("/v1/dashboard/billing/subscription") != std::string_view::npos) {
            return {200, R"({"hard_limit_usd": 20.0})", ""};
        }
        return {200, R"({"total_usage": 500})", ""};
    });
    CHECK(pm_claude_both.save_claude_oauth_token("oauth-token-123"));
    CHECK(pm_claude_both.save_claude_relay("https://relay.example.com", "sk-relay-both"));
    pm_claude_both.refresh_one(ipc::ProviderId::ClaudeCode);
    CHECK(!pm_claude_both.states()[1].failed);
    CHECK(pm_claude_both.states()[1].metrics.size() == 4);  // 2 subscription windows + 2 relay balance metrics
    CHECK(std::fabs(pm_claude_both.states()[1].metrics[0].value - 75.0) < 1e-6);
    CHECK(std::fabs(pm_claude_both.states()[1].metrics[2].value - 15.0) < 1e-6);

    std::filesystem::remove(codex_file, ec);
    std::filesystem::remove_all(codex_dir, ec);

    std::cout << "providers_test: all assertions passed\n";
    return 0;
}
