#include "providers.h"

#include "json_mini.h"
#include "otlp_receiver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>
#endif

namespace quota {

namespace {

constexpr const wchar_t* kDeepSeekCredTarget = L"QuotaMonitor/DeepSeek";

std::int64_t current_unix_sec() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

double clamp_pct(double v) {
    return std::max(0.0, std::min(100.0, v));
}

std::string currency_symbol(std::string_view code) {
    if (code == "CNY" || code == "RMB") return "¥";
    if (code == "USD") return "$";
    if (code == "EUR") return "€";
    return std::string(code);
}

std::string format_number_compact(double v) {
    if (std::fabs(v - std::round(v)) < 1e-6) {
        return std::to_string(static_cast<long long>(std::llround(v)));
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return std::string(buf);
}

}  // namespace

bool ProviderManager::parse_codex_usage_json(std::string_view json_text, std::int64_t now_sec,
                                             ipc::ProviderState& out) {
    json::Value root;
    if (!json::parse(json_text, root) || !root.is_object()) {
        out.failed = true;
        out.error = "invalid codex json";
        return false;
    }

    ipc::ProviderState next;
    next.updated = now_sec;

    auto parse_window = [&](const json::Value* win, const std::string& group, const std::string& label) {
        if (!win || !win->is_object()) return;
        double remaining = -1.0;
        double val = 0.0;
        if (json::as_double(win->find("remaining_percent"), val)) {
            remaining = clamp_pct(val);
        } else if (json::as_double(win->find("used_percent"), val)) {
            remaining = clamp_pct(100.0 - val);
        } else {
            return;
        }
        std::int64_t reset = 0;
        if (!json::as_int64(win->find("resets_at"), reset)) {
            json::as_int64(win->find("reset"), reset);
        }
        next.metrics.push_back(ipc::Metric{group, label, remaining, "%", reset});
    };

    const json::Value* rl = root.find("rate_limits");
    if (!rl || !rl->is_object()) rl = &root;
    parse_window(rl->find("primary"), "5h", "5 小时窗口");
    parse_window(rl->find("secondary"), "7d", "7 天窗口");

    if (const auto* daily = root.find("daily"); daily && daily->is_array()) {
        for (const auto& item : daily->as_array()) {
            const auto* d = item.find("date");
            std::int64_t tok = 0;
            if (d && d->is_string() && json::as_int64(item.find("tokens"), tok) && tok >= 0) {
                next.daily.push_back(ipc::DailyUsage{d->as_string(), tok});
            }
        }
        if (next.daily.size() > 7) {
            next.daily.erase(next.daily.begin(),
                             next.daily.begin() + static_cast<std::ptrdiff_t>(next.daily.size() - 7));
        }
    }

    if (next.metrics.empty() && next.daily.empty()) {
        out.failed = true;
        out.error = "no codex metrics found";
        return false;
    }

    out = std::move(next);
    return true;
}

bool ProviderManager::parse_antigravity_usage_json(std::string_view json_text, std::int64_t now_sec,
                                                   ipc::ProviderState& out) {
    json::Value root;
    if (!json::parse(json_text, root) || !root.is_object()) {
        out.failed = true;
        out.error = "invalid agy json";
        return false;
    }

    ipc::ProviderState next;
    next.updated = now_sec;

    const json::Value* list = root.find("models");
    if (!list || !list->is_array()) list = root.find("quotas");
    if (!list || !list->is_array()) list = root.find("metrics");

    if (list && list->is_array()) {
        for (const auto& item : list->as_array()) {
            if (!item.is_object()) continue;
            std::string label;
            if (const auto* lv = item.find("label"); lv && lv->is_string()) label = lv->as_string();
            else if (const auto* nv = item.find("name"); nv && nv->is_string()) label = nv->as_string();
            else if (const auto* mv = item.find("model"); mv && mv->is_string()) label = mv->as_string();
            if (label.empty()) continue;

            std::string group = label;
            if (const auto* g = item.find("group"); g && g->is_string() && !g->as_string().empty()) {
                group = g->as_string();
            }

            double pct = -1.0;
            double v = 0.0;
            if (json::as_double(item.find("remaining_percent"), v)) {
                pct = clamp_pct(v);
            } else if (json::as_double(item.find("remainingFraction"), v)) {
                pct = clamp_pct(v * 100.0);
            } else if (json::as_double(item.find("value"), v)) {
                pct = clamp_pct(v);
            } else {
                continue;
            }

            std::int64_t reset = 0;
            if (!json::as_int64(item.find("reset"), reset)) {
                json::as_int64(item.find("reset_at"), reset);
            }
            next.metrics.push_back(ipc::Metric{group, label, pct, "%", reset});
        }
    }

    if (next.metrics.empty()) {
        out.failed = true;
        out.error = "no antigravity metrics found";
        return false;
    }

    out = std::move(next);
    return true;
}

bool ProviderManager::parse_deepseek_balance_json(std::string_view json_text, std::int64_t now_sec,
                                                  ipc::ProviderState& out) {
    json::Value root;
    if (!json::parse(json_text, root) || !root.is_object()) {
        out.failed = true;
        out.error = "invalid deepseek json";
        return false;
    }

    const auto* infos = root.find("balance_infos");
    if (!infos || !infos->is_array() || infos->as_array().empty()) {
        out.failed = true;
        out.error = "missing balance_infos";
        return false;
    }

    ipc::ProviderState next;
    next.updated = now_sec;

    for (const auto& info : infos->as_array()) {
        if (!info.is_object()) continue;
        const auto* cur = info.find("currency");
        double total = 0.0;
        if (!cur || !cur->is_string() || !json::as_double(info.find("total_balance"), total)) {
            continue;
        }
        const std::string sym = currency_symbol(cur->as_string());
        next.metrics.push_back(ipc::Metric{"api", "账户余额 (" + cur->as_string() + ")", total, sym, 0});
    }

    if (next.metrics.empty()) {
        out.failed = true;
        out.error = "no valid deepseek balance entries";
        return false;
    }

    out = std::move(next);
    return true;
}

bool ProviderManager::save_deepseek_key(const std::string& api_key) {
    if (api_key.empty()) return false;
#ifdef _WIN32
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<LPWSTR>(kDeepSeekCredTarget);
    cred.CredentialBlobSize = static_cast<DWORD>(api_key.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(api_key.data()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.UserName = const_cast<LPWSTR>(L"DeepSeek");
    if (!CredWriteW(&cred, 0)) {
        return false;
    }
#endif
    deepseek_key_ = api_key;
    return true;
}

bool ProviderManager::delete_deepseek_key() {
#ifdef _WIN32
    CredDeleteW(kDeepSeekCredTarget, CRED_TYPE_GENERIC, 0);
#endif
    deepseek_key_.clear();
    states_[static_cast<std::size_t>(ipc::ProviderId::DeepSeek)] = ipc::ProviderState{};
    return true;
}

bool ProviderManager::load_deepseek_key() {
#ifdef _WIN32
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(kDeepSeekCredTarget, CRED_TYPE_GENERIC, 0, &cred) || !cred) {
        deepseek_key_.clear();
        return false;
    }
    deepseek_key_.assign(reinterpret_cast<const char*>(cred->CredentialBlob), cred->CredentialBlobSize);
    CredFree(cred);
    return !deepseek_key_.empty();
#else
    return !deepseek_key_.empty();
#endif
}

HttpResponse ProviderManager::default_http_get(std::string_view url, std::string_view bearer_token) const {
    if (http_get_) return http_get_(url, bearer_token);
#ifdef _WIN32
    // Minimal WinHTTP HTTPS GET for https://api.deepseek.com/user/balance
    (void)url;
    HINTERNET hSession = WinHttpOpen(L"QuotaMonitor/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return {0, "", "WinHttpOpen failed"};

    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 10000);
    HINTERNET hConnect = WinHttpConnect(hSession, L"api.deepseek.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return {0, "", "WinHttpConnect failed"};
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", L"/user/balance", nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return {0, "", "WinHttpOpenRequest failed"};
    }

    std::wstring auth = L"Authorization: Bearer ";
    for (unsigned char c : bearer_token) auth.push_back(static_cast<wchar_t>(c));
    auth += L"\r\nAccept: application/json\r\n";

    HttpResponse resp;
    if (WinHttpSendRequest(hRequest, auth.c_str(), static_cast<DWORD>(auth.size()),
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
        resp.status = static_cast<int>(status);

        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, chunk.data(), avail, &read) || read == 0) break;
            resp.body.append(chunk.data(), read);
            if (resp.body.size() > 1024 * 1024) break;
        }
    } else {
        resp.error = "WinHttp request failed";
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return resp;
#else
    (void)url;
    (void)bearer_token;
    return {0, "", "HTTP transport not configured"};
#endif
}

CommandResult ProviderManager::default_exec_command(std::string_view cmd) const {
    if (exec_cmd_) return exec_cmd_(cmd);
#ifdef _WIN32
    std::string full(cmd);
    FILE* pipe = _popen(full.c_str(), "r");
#else
    std::string full(cmd);
    FILE* pipe = popen(full.c_str(), "r");
#endif
    if (!pipe) return {-1, "", "failed to launch command"};
    std::string output;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), pipe)) {
        output.append(buf);
        if (output.size() > 1024 * 1024) break;
    }
#ifdef _WIN32
    const int rc = _pclose(pipe);
#else
    const int rc = pclose(pipe);
#endif
    return {rc, std::move(output), ""};
}

void ProviderManager::refresh_all() {
    const std::int64_t now = current_unix_sec();
    refresh_codex(now);
    refresh_claude(now);
    refresh_antigravity(now);
    refresh_deepseek(now);
}

void ProviderManager::refresh_one(ipc::ProviderId id) {
    const std::int64_t now = current_unix_sec();
    switch (id) {
        case ipc::ProviderId::Codex: refresh_codex(now); break;
        case ipc::ProviderId::ClaudeCode: refresh_claude(now); break;
        case ipc::ProviderId::Antigravity: refresh_antigravity(now); break;
        case ipc::ProviderId::DeepSeek: refresh_deepseek(now); break;
    }
}

void ProviderManager::refresh_codex(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::Codex)];
    st.busy = true;
    if (!codex_snapshot_path_.empty()) {
        std::ifstream in(codex_snapshot_path_);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            parse_codex_usage_json(ss.str(), now_sec, st);
        } else {
            st.failed = true;
            st.error = "codex snapshot unreadable";
        }
    }
    st.busy = false;
}

void ProviderManager::refresh_claude(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::ClaudeCode)];
    st.busy = true;
    if (otlp_) {
        st.daily = otlp_->daily_summary();
        st.updated = now_sec;
        st.failed = false;
        st.error.clear();
    }
    st.busy = false;
}

void ProviderManager::refresh_antigravity(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::Antigravity)];
    st.busy = true;
    const CommandResult res = default_exec_command("agy usage --json");
    if (res.exit_code == 0 && !res.stdout_text.empty()) {
        parse_antigravity_usage_json(res.stdout_text, now_sec, st);
    } else {
        st.failed = true;
        st.error = res.error.empty() ? "agy usage --json failed" : res.error;
    }
    st.busy = false;
}

void ProviderManager::refresh_deepseek(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::DeepSeek)];
    if (deepseek_key_.empty()) {
        st.busy = false;
        st.failed = false;
        st.metrics.clear();
        return;
    }
    st.busy = true;
    const HttpResponse resp = default_http_get("https://api.deepseek.com/user/balance", deepseek_key_);
    if (resp.status == 200 && !resp.body.empty()) {
        parse_deepseek_balance_json(resp.body, now_sec, st);
    } else {
        st.failed = true;
        st.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
    }
    st.busy = false;
}

std::string ProviderManager::serialize_state_message_json(bool usage_on) const {
    std::ostringstream ss;
    ss << "{\"type\":\"state\",\"key\":" << (has_deepseek_key() ? "true" : "false")
       << ",\"usage\":" << (usage_on ? "true" : "false") << ",\"data\":[";
    for (std::size_t i = 0; i < states_.size(); ++i) {
        if (i > 0) ss << ",";
        const auto& st = states_[i];
        ss << "{\"updated\":" << st.updated
           << ",\"busy\":" << (st.busy ? "true" : "false")
           << ",\"failed\":" << (st.failed ? "true" : "false")
           << ",\"error\":" << json::escape_string(st.error)
           << ",\"metrics\":[";
        for (std::size_t j = 0; j < st.metrics.size(); ++j) {
            if (j > 0) ss << ",";
            const auto& m = st.metrics[j];
            ss << "{\"group\":" << json::escape_string(m.group)
               << ",\"label\":" << json::escape_string(m.label)
               << ",\"value\":" << format_number_compact(m.value)
               << ",\"unit\":" << json::escape_string(m.unit)
               << ",\"reset\":" << m.reset << "}";
        }
        ss << "],\"daily\":[";
        for (std::size_t j = 0; j < st.daily.size(); ++j) {
            if (j > 0) ss << ",";
            const auto& d = st.daily[j];
            ss << "{\"date\":" << json::escape_string(d.date)
               << ",\"tokens\":" << d.tokens << "}";
        }
        ss << "]}";
    }
    ss << "]}";
    return ss.str();
}

}  // namespace quota
