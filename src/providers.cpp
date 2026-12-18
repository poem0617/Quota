#include "providers.h"

#include "aliyun_bss.h"
#include "json_mini.h"
#include "otlp_receiver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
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
constexpr const wchar_t* kClaudeRelayCredTarget = L"QuotaMonitor/ClaudeRelay";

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

std::string trim_copy(std::string_view s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

std::string provider_display_name(ipc::ProviderId id) {
    switch (id) {
        case ipc::ProviderId::Codex: return "Codex";
        case ipc::ProviderId::ClaudeCode: return "Claude Code";
        case ipc::ProviderId::Antigravity: return "Antigravity";
        case ipc::ProviderId::DeepSeek: return "DeepSeek / 阿里云";
    }
    return "Quota";
}

std::string make_metric_key(ipc::ProviderId id, const ipc::Metric& m) {
    return std::to_string(static_cast<int>(id)) + ":" + m.group + ":" + m.label;
}

std::string env_var_utf8(const char* name) {
#ifdef _WIN32
    char* val = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&val, &len, name) == 0 && val) {
        std::string s(val);
        std::free(val);
        return s;
    }
    return {};
#else
    const char* val = std::getenv(name);
    return val ? std::string(val) : std::string{};
#endif
}

std::string format_local_date(std::int64_t unix_sec) {
    std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_local{};
#ifdef _WIN32
    localtime_s(&tm_local, &tt);
#else
    localtime_r(&tt, &tm_local);
#endif
    char buf[40]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tm_local.tm_year + 1900, tm_local.tm_mon + 1, tm_local.tm_mday);
    return std::string(buf);
}

#ifdef _WIN32
bool cred_write_utf8(const wchar_t* target, const wchar_t* user, std::string_view value) {
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<LPWSTR>(target);
    cred.CredentialBlobSize = static_cast<DWORD>(value.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(value.data()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.UserName = const_cast<LPWSTR>(user);
    return CredWriteW(&cred, 0) == TRUE;
}

std::string cred_read_utf8(const wchar_t* target) {
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &cred) || !cred) return {};
    std::string out(reinterpret_cast<const char*>(cred->CredentialBlob), cred->CredentialBlobSize);
    CredFree(cred);
    return out;
}
#endif

}  // namespace

void ProviderManager::set_data_dir(std::filesystem::path dir) {
    data_dir_ = std::move(dir);
}

std::filesystem::path ProviderManager::resolve_codex_home() const {
    if (!codex_home_override_.empty()) return codex_home_override_;
    const std::string codex_home = env_var_utf8("CODEX_HOME");
    if (!codex_home.empty()) return std::filesystem::path(codex_home);
#ifdef _WIN32
    const std::string home = env_var_utf8("USERPROFILE");
#else
    const std::string home = env_var_utf8("HOME");
#endif
    if (home.empty()) return {};
    return std::filesystem::path(home) / ".codex";
}

bool ProviderManager::parse_aliyun_key_pair(std::string_view raw, std::string& out_id, std::string& out_secret) {
    std::string s = trim_copy(raw);
    if (s.rfind("aliyun:", 0) == 0) {
        s = s.substr(7);
    }
    const auto sep = s.find(':');
    if (sep == std::string::npos) return false;
    std::string id = trim_copy(std::string_view(s).substr(0, sep));
    std::string secret = trim_copy(std::string_view(s).substr(sep + 1));
    if (id.empty() || secret.empty()) return false;
    // Recognize Aliyun AccessKey IDs (typically start with LTAI) or explicit aliyun: prefix
    if (raw.rfind("aliyun:", 0) != 0 && id.rfind("LTAI", 0) != 0) return false;
    out_id = std::move(id);
    out_secret = std::move(secret);
    return true;
}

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

    // Both 5h and 7d windows share the same group ("codex") so ui/index.html renders BOTH simultaneously!
    auto parse_window = [&](const json::Value* win, const std::string& label) {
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
        next.metrics.push_back(ipc::Metric{"codex", label, remaining, "%", reset, {}});
    };

    const json::Value* rl = root.find("rate_limits");
    if (!rl || !rl->is_object()) rl = &root;
    parse_window(rl->find("primary"), "5 小时窗口");
    parse_window(rl->find("secondary"), "7 天周额度");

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

bool ProviderManager::parse_codex_sessions_dir(const std::filesystem::path& sessions_dir,
                                               std::int64_t now_sec,
                                               ipc::ProviderState& out) {
    std::error_code ec;
    if (sessions_dir.empty() || !std::filesystem::exists(sessions_dir, ec)) {
        return false;
    }

    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
    for (auto it = std::filesystem::recursive_directory_iterator(sessions_dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (it->path().extension() == ".jsonl") {
            files.emplace_back(it->last_write_time(ec), it->path());
        }
    }
    if (files.empty()) return false;

    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return a.first > b.first;
    });
    if (files.size() > 32) files.resize(32);

    ipc::ProviderState next;
    next.updated = now_sec;
    std::map<std::string, std::int64_t> daily_totals;
    bool got_rate_limits = false;

    for (const auto& [mtime, path] : files) {
        (void)mtime;
        std::ifstream in(path);
        if (!in) continue;

        std::string line;
        std::int64_t session_max_tokens = 0;
        std::string session_date;
        std::vector<ipc::Metric> file_metrics;

        while (std::getline(in, line)) {
            if (line.find("rate_limits") == std::string::npos &&
                line.find("total_token_usage") == std::string::npos) {
                continue;
            }
            json::Value row;
            if (!json::parse(line, row) || !row.is_object()) continue;

            if (const auto* ts = row.find("timestamp"); ts && ts->is_string() && ts->as_string().size() >= 10) {
                session_date = ts->as_string().substr(0, 10);
            }

            const json::Value* payload = row.find("payload");
            if (!payload || !payload->is_object()) payload = &row;

            if (const auto* rl = payload->find("rate_limits"); rl && rl->is_object()) {
                file_metrics.clear();
                auto read_win = [&](const json::Value* w, const std::string& l) {
                    if (!w || !w->is_object()) return;
                    double val = 0.0;
                    double rem = -1.0;
                    if (json::as_double(w->find("remaining_percent"), val)) rem = clamp_pct(val);
                    else if (json::as_double(w->find("used_percent"), val)) rem = clamp_pct(100.0 - val);
                    else return;
                    std::int64_t reset = 0;
                    if (!json::as_int64(w->find("resets_at"), reset)) json::as_int64(w->find("reset"), reset);
                    file_metrics.push_back(ipc::Metric{"codex", l, rem, "%", reset, {}});
                };
                read_win(rl->find("primary"), "5 小时窗口");
                read_win(rl->find("secondary"), "7 天周额度");
            }

            if (const auto* info = payload->find("info"); info && info->is_object()) {
                if (const auto* total = info->find("total_token_usage"); total && total->is_object()) {
                    std::int64_t tok = 0;
                    if (json::as_int64(total->find("total_tokens"), tok) && tok > session_max_tokens) {
                        session_max_tokens = tok;
                    }
                }
            }
        }

        if (!got_rate_limits && !file_metrics.empty()) {
            next.metrics = std::move(file_metrics);
            got_rate_limits = true;
        }
        if (session_max_tokens > 0) {
            if (session_date.empty()) session_date = format_local_date(now_sec);
            daily_totals[session_date] += session_max_tokens;
        }
    }

    for (const auto& [d, tok] : daily_totals) {
        next.daily.push_back(ipc::DailyUsage{d, tok});
    }
    if (next.daily.size() > 7) {
        next.daily.erase(next.daily.begin(),
                         next.daily.begin() + static_cast<std::ptrdiff_t>(next.daily.size() - 7));
    }

    if (next.metrics.empty() && next.daily.empty()) return false;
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

    const json::Value* container = &root;
    if (const auto* u = root.find("usage"); u && u->is_object()) container = u;
    else if (const auto* d = root.find("data"); d && d->is_object()) container = d;

    const json::Value* list = container->find("models");
    if (!list || !list->is_array()) list = container->find("quotas");
    if (!list || !list->is_array()) list = container->find("metrics");
    if (!list || !list->is_array()) list = container->find("windows");
    if (!list || !list->is_array()) list = container->find("buckets");

    if (list && list->is_array()) {
        for (const auto& item : list->as_array()) {
            if (!item.is_object()) continue;
            std::string label;
            if (const auto* lv = item.find("label"); lv && lv->is_string()) label = lv->as_string();
            else if (const auto* nv = item.find("name"); nv && nv->is_string()) label = nv->as_string();
            else if (const auto* mv = item.find("model"); mv && mv->is_string()) label = mv->as_string();
            else if (const auto* iv = item.find("id"); iv && iv->is_string()) label = iv->as_string();
            if (label.empty()) continue;

            std::string group = "antigravity";
            if (const auto* g = item.find("group"); g && g->is_string() && !g->as_string().empty()) {
                group = g->as_string();
            }

            double pct = -1.0;
            double v = 0.0;
            if (json::as_double(item.find("remaining_percent"), v)) {
                pct = clamp_pct(v);
            } else if (json::as_double(item.find("percent_left"), v)) {
                pct = clamp_pct(v);
            } else if (json::as_double(item.find("remainingFraction"), v)) {
                pct = clamp_pct(v * 100.0);
            } else if (json::as_double(item.find("remaining_fraction"), v)) {
                pct = clamp_pct(v * 100.0);
            } else if (json::as_double(item.find("used_percent"), v)) {
                pct = clamp_pct(100.0 - v);
            } else if (json::as_double(item.find("value"), v)) {
                pct = clamp_pct(v);
            } else {
                continue;
            }

            std::int64_t reset = 0;
            if (!json::as_int64(item.find("reset"), reset)) {
                if (!json::as_int64(item.find("reset_at"), reset)) {
                    json::as_int64(item.find("resets_at"), reset);
                }
            }
            if (reset > 10'000'000'000LL) reset /= 1000;  // normalize milliseconds to seconds
            next.metrics.push_back(ipc::Metric{group, label, pct, "%", reset, {}});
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
        next.metrics.push_back(ipc::Metric{"api", "DeepSeek 余额 (" + cur->as_string() + ")", total, sym, 0, {}});
    }

    if (next.metrics.empty()) {
        out.failed = true;
        out.error = "no valid deepseek balance entries";
        return false;
    }

    out = std::move(next);
    return true;
}

bool ProviderManager::parse_claude_relay_billing_json(std::string_view sub_json,
                                                      std::string_view usage_json,
                                                      std::int64_t now_sec,
                                                      ipc::ProviderState& out) {
    json::Value sub;
    if (!json::parse(sub_json, sub) || !sub.is_object()) return false;

    double hard_limit = 0.0;
    if (!json::as_double(sub.find("hard_limit_usd"), hard_limit)) {
        if (!json::as_double(sub.find("system_hard_limit_usd"), hard_limit)) {
            return false;
        }
    }

    double used_usd = 0.0;
    json::Value usage;
    if (!usage_json.empty() && json::parse(usage_json, usage) && usage.is_object()) {
        double total_cents = 0.0;
        if (json::as_double(usage.find("total_usage"), total_cents) && total_cents >= 0.0) {
            used_usd = total_cents / 100.0;
        }
    }

    const double remaining_usd = std::max(0.0, hard_limit - used_usd);
    out.updated = now_sec;
    out.failed = false;
    out.error.clear();
    out.metrics.clear();
    out.metrics.push_back(ipc::Metric{"relay", "中转剩余额度", remaining_usd, "$", 0, {}});
    out.metrics.push_back(ipc::Metric{"relay", "中转已用额度", used_usd, "$", 0, {}});
    return true;
}

void ProviderManager::load_history() {
    if (data_dir_.empty()) return;
    std::ifstream in(data_dir_ / "history-v1.json");
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    json::Value root;
    if (!json::parse(ss.str(), root) || !root.is_object()) return;

    hourly_history_.clear();
    const std::int64_t min_hour = (current_unix_sec() / 3600) - 24;
    if (const auto* series = root.find("series"); series && series->is_object()) {
        for (const auto& [mkey, buckets] : series->as_object()) {
            if (!buckets.is_object()) continue;
            for (const auto& [hstr, val] : buckets.as_object()) {
                char* endp = nullptr;
                const std::int64_t h = std::strtoll(hstr.c_str(), &endp, 10);
                double v = 0.0;
                if (endp && *endp == '\0' && h >= min_hour && json::as_double(&val, v)) {
                    hourly_history_[mkey][h] = v;
                }
            }
        }
    }
}

void ProviderManager::save_history() const {
    if (data_dir_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(data_dir_, ec);

    const auto tmp = data_dir_ / "history-v1.json.tmp";
    const auto dst = data_dir_ / "history-v1.json";
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return;

    out << "{\n  \"version\": 1,\n  \"series\": {\n";
    bool first_series = true;
    for (const auto& [mkey, buckets] : hourly_history_) {
        if (buckets.empty()) continue;
        if (!first_series) out << ",\n";
        first_series = false;
        out << "    " << json::escape_string(mkey) << ": {";
        bool first_b = true;
        for (const auto& [h, v] : buckets) {
            if (!first_b) out << ", ";
            first_b = false;
            out << "\"" << h << "\": " << format_number_compact(v);
        }
        out << "}";
    }
    out << "\n  }\n}\n";
    out.close();

    std::filesystem::rename(tmp, dst, ec);
}

void ProviderManager::clear_history() {
    hourly_history_.clear();
    alerted_windows_.clear();
    for (auto& st : states_) {
        for (auto& m : st.metrics) {
            m.hourly.fill(std::nullopt);
        }
    }
    if (!data_dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove(data_dir_ / "history-v1.json", ec);
    }
}

void ProviderManager::record_hourly_observations(ipc::ProviderId id, std::int64_t now_sec) {
    const auto idx = static_cast<std::size_t>(id);
    if (idx >= states_.size()) return;
    const std::int64_t cur_hour = now_sec / 3600;
    const std::int64_t min_hour = cur_hour - 23;
    bool changed = false;

    for (const auto& m : states_[idx].metrics) {
        const std::string key = make_metric_key(id, m);
        auto& buckets = hourly_history_[key];
        buckets[cur_hour] = m.value;
        for (auto it = buckets.begin(); it != buckets.end();) {
            if (it->first < min_hour) it = buckets.erase(it);
            else ++it;
        }
        changed = true;
    }

    if (changed) save_history();
}

void ProviderManager::populate_hourly_arrays(ipc::ProviderId id, std::int64_t now_sec) {
    const auto idx = static_cast<std::size_t>(id);
    if (idx >= states_.size()) return;
    const std::int64_t cur_hour = now_sec / 3600;

    for (auto& m : states_[idx].metrics) {
        m.hourly.fill(std::nullopt);
        auto it = hourly_history_.find(make_metric_key(id, m));
        if (it == hourly_history_.end()) continue;
        for (std::size_t slot = 0; slot < 24; ++slot) {
            const std::int64_t target_hour = cur_hour - static_cast<std::int64_t>(23 - slot);
            auto bit = it->second.find(target_hour);
            if (bit != it->second.end()) {
                m.hourly[slot] = bit->second;
            }
        }
    }
}

std::vector<QuotaAlert> ProviderManager::collect_new_alerts(std::int64_t now_sec) {
    const std::int64_t now = now_sec > 0 ? now_sec : current_unix_sec();
    std::vector<QuotaAlert> alerts;

    for (std::size_t i = 0; i < states_.size(); ++i) {
        const auto pid = static_cast<ipc::ProviderId>(i);
        const auto& st = states_[i];
        if (st.failed) continue;
        for (const auto& m : st.metrics) {
            if (m.unit != "%") continue;
            if (m.reset > 0 && m.reset <= now) continue;
            if (m.value > kLowQuotaAlertPercent) continue;

            const std::string alert_key = make_metric_key(pid, m) + "@" + std::to_string(m.reset);
            if (alerted_windows_.insert(alert_key).second) {
                QuotaAlert a;
                a.provider = pid;
                a.title = provider_display_name(pid) + " 额度偏低";
                a.body = m.label + " 仅剩 " + format_number_compact(m.value) + "%";
                alerts.push_back(std::move(a));
            }
        }
    }
    return alerts;
}

bool ProviderManager::save_deepseek_key(const std::string& api_key) {
    const std::string cleaned = trim_copy(api_key);
    if (cleaned.empty()) return false;
#ifdef _WIN32
    if (!cred_write_utf8(kDeepSeekCredTarget, L"DeepSeek", cleaned)) {
        return false;
    }
#endif
    deepseek_key_ = cleaned;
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
    deepseek_key_ = cred_read_utf8(kDeepSeekCredTarget);
#endif
    return !deepseek_key_.empty();
}

bool ProviderManager::save_claude_relay(const std::string& base_url, const std::string& api_key) {
    std::string url = trim_copy(base_url);
    std::string key = trim_copy(api_key);
    while (!url.empty() && url.back() == '/') url.pop_back();
    if (url.empty() || key.empty()) return false;
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) {
        url = "https://" + url;
    }
    const std::string packed = url + "\n" + key;
#ifdef _WIN32
    if (!cred_write_utf8(kClaudeRelayCredTarget, L"ClaudeRelay", packed)) {
        return false;
    }
#endif
    claude_relay_url_ = std::move(url);
    claude_relay_key_ = std::move(key);
    return true;
}

bool ProviderManager::delete_claude_relay() {
#ifdef _WIN32
    CredDeleteW(kClaudeRelayCredTarget, CRED_TYPE_GENERIC, 0);
#endif
    claude_relay_url_.clear();
    claude_relay_key_.clear();
    states_[static_cast<std::size_t>(ipc::ProviderId::ClaudeCode)].metrics.clear();
    return true;
}

bool ProviderManager::load_claude_relay() {
#ifdef _WIN32
    const std::string packed = cred_read_utf8(kClaudeRelayCredTarget);
    const auto nl = packed.find('\n');
    if (nl != std::string::npos) {
        claude_relay_url_ = packed.substr(0, nl);
        claude_relay_key_ = packed.substr(nl + 1);
    } else {
        claude_relay_url_.clear();
        claude_relay_key_.clear();
    }
#endif
    return has_claude_relay();
}

HttpResponse ProviderManager::default_http_get(std::string_view url, std::string_view bearer_token) const {
    if (http_get_) return http_get_(url, bearer_token);
#ifdef _WIN32
    std::wstring wurl;
    wurl.reserve(url.size());
    for (unsigned char c : url) wurl.push_back(static_cast<wchar_t>(c));

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[4096]{};
    wchar_t extra[4096]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = ARRAYSIZE(extra);
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return {0, "", "invalid url"};
    }
    const std::wstring full_path = std::wstring(path) + std::wstring(extra);

    HINTERNET hSession = WinHttpOpen(L"QuotaMonitor/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return {0, "", "WinHttpOpen failed"};

    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 10000);
    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return {0, "", "WinHttpConnect failed"};
    }

    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", full_path.c_str(), nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return {0, "", "WinHttpOpenRequest failed"};
    }

    std::wstring hdrs = L"Accept: application/json\r\n";
    if (!bearer_token.empty()) {
        hdrs += L"Authorization: Bearer ";
        for (unsigned char c : bearer_token) hdrs.push_back(static_cast<wchar_t>(c));
        hdrs += L"\r\n";
    }

    HttpResponse resp;
    if (WinHttpSendRequest(hRequest, hdrs.c_str(), static_cast<DWORD>(hdrs.size()),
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
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return {-1, "", "CreatePipe failed"};
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = nullptr;

    std::wstring wcmd = L"cmd.exe /C ";
    for (unsigned char c : cmd) wcmd.push_back(static_cast<wchar_t>(c));

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(
        nullptr, wcmd.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        return {-1, "", "CreateProcessW failed"};
    }

    std::string output;
    char buf[2048];
    DWORD nread = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        DWORD avail = 0;
        if (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            if (!ReadFile(read_pipe, buf, sizeof(buf), &nread, nullptr) || nread == 0) break;
            output.append(buf, nread);
            if (output.size() > 1024 * 1024) break;
        } else if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                if (!ReadFile(read_pipe, buf, sizeof(buf), &nread, nullptr) || nread == 0) break;
                output.append(buf, nread);
                if (output.size() > 1024 * 1024) break;
            }
            break;
        }
    }

    DWORD exit_code = 1;
    if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
    } else {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(read_pipe);
    return {static_cast<int>(exit_code), std::move(output), ""};
#else
    std::string full(cmd);
    FILE* pipe = popen(full.c_str(), "r");
    if (!pipe) return {-1, "", "failed to launch command"};
    std::string output;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), pipe)) {
        output.append(buf);
        if (output.size() > 1024 * 1024) break;
    }
    const int rc = pclose(pipe);
    return {rc, std::move(output), ""};
#endif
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
    bool ok = false;

    if (!codex_snapshot_path_.empty()) {
        std::ifstream in(codex_snapshot_path_);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            ok = parse_codex_usage_json(ss.str(), now_sec, st);
        }
    }

    if (!ok) {
        const auto codex_home = resolve_codex_home();
        if (!codex_home.empty()) {
            ok = parse_codex_sessions_dir(codex_home / "sessions", now_sec, st);
        }
    }

    if (ok) {
        record_hourly_observations(ipc::ProviderId::Codex, now_sec);
        populate_hourly_arrays(ipc::ProviderId::Codex, now_sec);
    }
    st.busy = false;
}

void ProviderManager::refresh_claude(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::ClaudeCode)];
    st.busy = true;

    if (otlp_) {
        st.daily = otlp_->daily_summary();
        st.updated = now_sec;
    }

    if (has_claude_relay()) {
        const std::string today = format_local_date(now_sec);
        const std::string month_start = today.size() >= 7 ? (today.substr(0, 7) + "-01") : today;
        const std::string tomorrow = format_local_date(now_sec + 86400);
        const std::string sub_url = claude_relay_url_ + "/v1/dashboard/billing/subscription";
        const std::string usage_url = claude_relay_url_ + "/v1/dashboard/billing/usage?start_date=" +
                                      month_start + "&end_date=" + tomorrow;
        const HttpResponse sub_resp = default_http_get(sub_url, claude_relay_key_);
        const HttpResponse usage_resp = default_http_get(usage_url, claude_relay_key_);

        if (sub_resp.status == 200 &&
            parse_claude_relay_billing_json(sub_resp.body,
                                            usage_resp.status == 200 ? usage_resp.body : "",
                                            now_sec, st)) {
            record_hourly_observations(ipc::ProviderId::ClaudeCode, now_sec);
            populate_hourly_arrays(ipc::ProviderId::ClaudeCode, now_sec);
        } else {
            st.failed = true;
            st.error = sub_resp.error.empty()
                           ? ("中转查询失败 (HTTP " + std::to_string(sub_resp.status) + ")，请检查中转域名与 Key")
                           : sub_resp.error;
        }
    } else {
        st.metrics.clear();
        st.failed = false;
        st.error.clear();
    }

    st.busy = false;
}

void ProviderManager::refresh_antigravity(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::Antigravity)];
    st.busy = true;
    CommandResult res = default_exec_command("agy usage --json");
#ifdef _WIN32
    if (res.exit_code != 0) {
        const std::string local_app = env_var_utf8("LOCALAPPDATA");
        const std::string home = env_var_utf8("USERPROFILE");
        const std::vector<std::filesystem::path> fallbacks = {
            std::filesystem::path(local_app) / "Programs" / "Antigravity" / "bin" / "agy.exe",
            std::filesystem::path(local_app) / "Antigravity" / "bin" / "agy.exe",
            std::filesystem::path(home) / ".antigravity" / "bin" / "agy.exe",
        };
        std::error_code ec;
        for (const auto& p : fallbacks) {
            if (!p.empty() && std::filesystem::exists(p, ec)) {
                res = default_exec_command("\"" + p.string() + "\" usage --json");
                if (res.exit_code == 0) break;
            }
        }
    }
#endif
    if (res.exit_code == 0 && !res.stdout_text.empty() &&
        parse_antigravity_usage_json(res.stdout_text, now_sec, st)) {
        record_hourly_observations(ipc::ProviderId::Antigravity, now_sec);
        populate_hourly_arrays(ipc::ProviderId::Antigravity, now_sec);
    } else {
        st.failed = true;
        st.error = "未检测到已登录的 agy 工具（请先安装并登录 Antigravity CLI）";
    }
    st.busy = false;
}

void ProviderManager::refresh_deepseek(std::int64_t now_sec) {
    auto& st = states_[static_cast<std::size_t>(ipc::ProviderId::DeepSeek)];
    if (deepseek_key_.empty()) {
        st.busy = false;
        st.failed = false;
        st.metrics.clear();
        st.error.clear();
        return;
    }
    st.busy = true;

    std::string ak_id, ak_secret;
    if (parse_aliyun_key_pair(deepseek_key_, ak_id, ak_secret)) {
        const std::string nonce1 = "c" + std::to_string(now_sec);
        const std::string nonce2 = "b" + std::to_string(now_sec);
        const std::string coupon_url = aliyun::build_signed_bss_url(
            ak_id, ak_secret, "QueryCashCoupons", now_sec, nonce1, {{"EffectiveOrNot", "true"}});
        const std::string bal_url = aliyun::build_signed_bss_url(
            ak_id, ak_secret, "QueryAccountBalance", now_sec, nonce2);

        const HttpResponse c_resp = default_http_get(coupon_url, "");
        const HttpResponse b_resp = default_http_get(bal_url, "");

        ipc::ProviderState next;
        next.updated = now_sec;

        double coupon_bal = 0.0;
        int coupon_cnt = 0;
        if (c_resp.status == 200 && aliyun::parse_cash_coupons_json(c_resp.body, coupon_bal, coupon_cnt)) {
            next.metrics.push_back(ipc::Metric{"api", "阿里云代金券 (" + std::to_string(coupon_cnt) + "张)", coupon_bal, "¥", 0, {}});
        }

        double cash_bal = 0.0;
        std::string cur;
        if (b_resp.status == 200 && aliyun::parse_account_balance_json(b_resp.body, cash_bal, cur)) {
            next.metrics.push_back(ipc::Metric{"api", "阿里云账户余额", cash_bal, currency_symbol(cur), 0, {}});
        }

        if (!next.metrics.empty()) {
            st = std::move(next);
            record_hourly_observations(ipc::ProviderId::DeepSeek, now_sec);
            populate_hourly_arrays(ipc::ProviderId::DeepSeek, now_sec);
        } else {
            st.failed = true;
            std::string detail;
            json::Value err;
            const std::string& raw_err = !c_resp.body.empty() ? c_resp.body : b_resp.body;
            if (json::parse(raw_err, err) && err.is_object()) {
                if (const auto* m = err.find("Message"); m && m->is_string()) detail = m->as_string();
                else if (const auto* c = err.find("Code"); c && c->is_string()) detail = c->as_string();
            }
            st.error = detail.empty()
                           ? ("阿里云 BSS 查询失败 (HTTP " + std::to_string(c_resp.status ? c_resp.status : b_resp.status) +
                              ")，请确认 RAM 已授予 AliyunBSSReadOnlyAccess")
                           : ("阿里云返回错误：" + detail);
        }
    } else {
        const HttpResponse resp = default_http_get("https://api.deepseek.com/user/balance", deepseek_key_);
        if (resp.status == 200 && !resp.body.empty() &&
            parse_deepseek_balance_json(resp.body, now_sec, st)) {
            record_hourly_observations(ipc::ProviderId::DeepSeek, now_sec);
            populate_hourly_arrays(ipc::ProviderId::DeepSeek, now_sec);
        } else {
            st.failed = true;
            if (resp.status == 401) {
                st.error = "密钥验证失败 (401)：若查阿里云 300 元学生券，请填 RAM 的 LTAIxxx:AccessKeySecret（百炼 sk- 密钥无账单权限）";
            } else {
                st.error = resp.error.empty() ? ("DeepSeek 查询失败 (HTTP " + std::to_string(resp.status) + ")") : resp.error;
            }
        }
    }
    st.busy = false;
}

std::string ProviderManager::serialize_state_message_json(bool usage_on) const {
    std::ostringstream ss;
    ss << "{\"type\":\"state\",\"key\":" << (has_deepseek_key() ? "true" : "false")
       << ",\"relay\":" << (has_claude_relay() ? "true" : "false")
       << ",\"relayUrl\":" << json::escape_string(claude_relay_url_)
       << ",\"usage\":" << (usage_on ? "true" : "false") << ",\"data\":[";
    for (std::size_t i = 0; i < states_.size(); ++i) {
        if (i > 0) ss << ",";
        const auto& st = states_[i];
        ss << "{\"updated\":" << st.updated
           << ",\"busy\":" << (st.busy ? "true" : "false")
           << ",\"failed\":" << (st.failed ? "true" : "false")
           << ",\"status\":" << json::escape_string(st.error)
           << ",\"error\":" << json::escape_string(st.error)
           << ",\"metrics\":[";
        for (std::size_t j = 0; j < st.metrics.size(); ++j) {
            if (j > 0) ss << ",";
            const auto& m = st.metrics[j];
            ss << "{\"group\":" << json::escape_string(m.group)
               << ",\"label\":" << json::escape_string(m.label)
               << ",\"value\":" << format_number_compact(m.value)
               << ",\"unit\":" << json::escape_string(m.unit)
               << ",\"reset\":" << m.reset
               << ",\"hourly\":[";
            for (std::size_t h = 0; h < 24; ++h) {
                if (h > 0) ss << ",";
                if (m.hourly[h].has_value()) {
                    ss << format_number_compact(*m.hourly[h]);
                } else {
                    ss << "null";
                }
            }
            ss << "]}";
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
