#include "otlp_receiver.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <variant>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace quota {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSock = INVALID_SOCKET;
void close_socket(NativeSocket s) {
    if (s != INVALID_SOCKET) ::closesocket(s);
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSock = -1;
void close_socket(NativeSocket s) {
    if (s >= 0) ::close(s);
}
#endif

std::int64_t current_unix_sec() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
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

// 128-bit FNV-1a style digest (two independent 64-bit lanes) for compact in-memory/persisted deduplication.
std::string compute_digest_hex(std::string_view data) {
    std::uint64_t h1 = 0xcbf29ce484222325ULL;
    std::uint64_t h2 = 0x84222325cbf29ce4ULL;
    for (unsigned char c : data) {
        h1 ^= c;
        h1 *= 0x100000001b3ULL;
        h2 ^= static_cast<unsigned char>(c ^ 0xA5u);
        h2 *= 0x100000001b3ULL;
    }
    char buf[33]{};
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(h1),
                  static_cast<unsigned long long>(h2));
    return std::string(buf);
}

// Minimal, safe RFC-8259 JSON value & parser (depth-limited, zero external dependencies).
struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data{nullptr};

    bool is_object() const { return std::holds_alternative<Object>(data); }
    bool is_array() const { return std::holds_alternative<Array>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_number() const { return std::holds_alternative<double>(data); }

    const Object& as_object() const { return std::get<Object>(data); }
    const Array& as_array() const { return std::get<Array>(data); }
    const std::string& as_string() const { return std::get<std::string>(data); }
    double as_number() const { return std::get<double>(data); }

    const JsonValue* find(std::string_view key) const {
        if (!is_object()) return nullptr;
        const auto& obj = as_object();
        auto it = obj.find(std::string(key));
        return it == obj.end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : s_(input) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 32;

    void skip_ws() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth || pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            std::string str;
            if (!parse_string(str)) return false;
            out.data = std::move(str);
            return true;
        }
        if (c == 't' && s_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f' && s_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n' && s_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return false;
    }

    bool parse_object(JsonValue& out, int depth) {
        ++pos_;  // '{'
        JsonValue::Object obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != '"') return false;
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            skip_ws();
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) {
        ++pos_;  // '['
        JsonValue::Array arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (pos_ < s_.size()) {
            skip_ws();
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            arr.push_back(std::move(val));
            skip_ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (s_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    unsigned int cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = s_[pos_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
                        else return false;
                    }
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        std::string tmp(s_.substr(start, pos_ - start));
        char* endp = nullptr;
        const double v = std::strtod(tmp.c_str(), &endp);
        if (!endp || *endp != '\0' || !std::isfinite(v)) return false;
        out.data = v;
        return true;
    }

    std::string_view s_;
    std::size_t pos_{0};
};

bool parse_int64_field(const JsonValue* v, std::int64_t& out) {
    if (!v) return false;
    if (v->is_number()) {
        const double d = v->as_number();
        if (!std::isfinite(d)) return false;
        out = static_cast<std::int64_t>(std::llround(d));
        return true;
    }
    if (v->is_string()) {
        const std::string& s = v->as_string();
        if (s.empty()) return false;
        char* endp = nullptr;
        const long long val = std::strtoll(s.c_str(), &endp, 10);
        if (!endp || *endp != '\0') return false;
        out = static_cast<std::int64_t>(val);
        return true;
    }
    return false;
}

bool parse_unix_nano_to_sec(const JsonValue* v, std::int64_t& out_sec) {
    std::int64_t ns = 0;
    if (!parse_int64_field(v, ns) || ns <= 0) return false;
    out_sec = ns / 1'000'000'000LL;
    return out_sec > 0;
}

std::string serialize_attrs_for_dedupe(const JsonValue* attrs) {
    if (!attrs || !attrs->is_array()) return {};
    std::vector<std::string> parts;
    for (const auto& item : attrs->as_array()) {
        const auto* k = item.find("key");
        const auto* v = item.find("value");
        if (!k || !k->is_string() || !v || !v->is_object()) continue;
        std::string val_str;
        if (const auto* sv = v->find("stringValue"); sv && sv->is_string()) val_str = sv->as_string();
        else if (const auto* iv = v->find("intValue"); iv) {
            std::int64_t n = 0;
            if (parse_int64_field(iv, n)) val_str = std::to_string(n);
        } else if (const auto* dv = v->find("doubleValue"); dv && dv->is_number()) {
            val_str = std::to_string(dv->as_number());
        }
        parts.push_back(k->as_string() + "=" + val_str);
    }
    std::sort(parts.begin(), parts.end());
    std::string joined;
    for (const auto& p : parts) {
        joined.append(p);
        joined.push_back(';');
    }
    return joined;
}

bool is_delta_temporality(const JsonValue* sum_obj) {
    const auto* t = sum_obj->find("aggregationTemporality");
    if (!t) return false;
    if (t->is_number()) {
        return static_cast<int>(std::llround(t->as_number())) == 1;
    }
    if (t->is_string()) {
        return t->as_string() == "AGGREGATION_TEMPORALITY_DELTA" || t->as_string() == "1";
    }
    return false;
}

}  // namespace

std::string OtlpReceiver::generate_hex_key() {
    std::array<unsigned char, 32> bytes{};
#ifdef _WIN32
    BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#else
    std::ifstream urandom("/dev/urandom", std::ios::binary);
    urandom.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
#endif
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

bool OtlpReceiver::is_valid_hex_key(std::string_view key) {
    if (key.size() != 64) return false;
    for (char c : key) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

bool OtlpReceiver::constant_time_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

void OtlpReceiver::set_data_dir(std::filesystem::path dir) {
    std::lock_guard<std::mutex> lock(mu_);
    data_dir_ = std::move(dir);
}

void OtlpReceiver::set_key_for_testing(std::string hex_key) {
    std::lock_guard<std::mutex> lock(mu_);
    local_key_ = std::move(hex_key);
}

std::string OtlpReceiver::local_key() const {
    std::lock_guard<std::mutex> lock(mu_);
    return local_key_;
}

bool OtlpReceiver::load_or_create_key() {
    std::lock_guard<std::mutex> lock(mu_);
    if (is_valid_hex_key(local_key_)) return true;

    if (!data_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(data_dir_, ec);
        const auto key_path = data_dir_ / "usage-key.txt";
        if (std::filesystem::exists(key_path, ec)) {
            std::ifstream in(key_path);
            std::string existing;
            std::getline(in, existing);
            existing = trim_ascii(existing);
            if (is_valid_hex_key(existing)) {
                local_key_ = std::move(existing);
                return true;
            }
        }
        local_key_ = generate_hex_key();
        std::ofstream out(key_path, std::ios::trunc);
        if (!out) return false;
        out << local_key_ << "\n";
        return out.good();
    }

    local_key_ = generate_hex_key();
    return true;
}

void OtlpReceiver::load_state_locked() {
    if (data_dir_.empty()) return;
    const auto path = data_dir_ / "usage-v1.json";
    std::ifstream in(path);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    JsonValue root;
    if (!JsonParser(ss.str()).parse(root) || !root.is_object()) return;

    daily_tokens_.clear();
    dedupe_.clear();

    if (const auto* daily = root.find("daily"); daily && daily->is_object()) {
        for (const auto& [date, val] : daily->as_object()) {
            std::int64_t tok = 0;
            if (parse_int64_field(&val, tok) && tok >= 0) {
                daily_tokens_[date] = tok;
            }
        }
    }
    if (const auto* ded = root.find("dedupe"); ded && ded->is_object()) {
        for (const auto& [digest, val] : ded->as_object()) {
            std::int64_t ts = 0;
            if (parse_int64_field(&val, ts) && ts > 0) {
                dedupe_[digest] = ts;
            }
        }
    }
    prune_locked(current_unix_sec());
}

void OtlpReceiver::save_state_locked() const {
    if (data_dir_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(data_dir_, ec);

    const auto tmp_path = data_dir_ / "usage-v1.json.tmp";
    const auto final_path = data_dir_ / "usage-v1.json";

    std::ofstream out(tmp_path, std::ios::trunc);
    if (!out) return;

    out << "{\n  \"version\": 1,\n  \"daily\": {\n";
    bool first = true;
    for (const auto& [date, tok] : daily_tokens_) {
        if (!first) out << ",\n";
        first = false;
        out << "    \"" << date << "\": " << tok;
    }
    out << "\n  },\n  \"dedupe\": {\n";
    first = true;
    for (const auto& [digest, ts] : dedupe_) {
        if (!first) out << ",\n";
        first = false;
        out << "    \"" << digest << "\": " << ts;
    }
    out << "\n  }\n}\n";
    out.close();

    std::filesystem::rename(tmp_path, final_path, ec);
}

void OtlpReceiver::prune_locked(std::int64_t now_unix_sec) {
    const std::int64_t cutoff = now_unix_sec - kMaxAgeSeconds;
    for (auto it = dedupe_.begin(); it != dedupe_.end();) {
        if (it->second < cutoff) {
            it = dedupe_.erase(it);
        } else {
            ++it;
        }
    }
    while (daily_tokens_.size() > kMaxDailyDays) {
        daily_tokens_.erase(daily_tokens_.begin());
    }
}

OtlpIngestResult OtlpReceiver::handle_http_request(
    std::string_view method,
    std::string_view path,
    const std::map<std::string, std::string>& headers_lower,
    std::string_view body,
    std::int64_t now_unix_sec) {
    if (method != "POST") {
        return {405, "method not allowed"};
    }
    if (path != "/v1/metrics") {
        return {404, "not found"};
    }
    if (body.size() > kMaxRequestBytes) {
        return {413, "payload too large"};
    }

    if (auto it = headers_lower.find("content-encoding"); it != headers_lower.end()) {
        const std::string enc = to_lower_ascii(trim_ascii(it->second));
        if (!enc.empty() && enc != "identity") {
            return {415, "compressed payload unsupported"};
        }
    }

    std::string expected_key;
    {
        std::lock_guard<std::mutex> lock(mu_);
        expected_key = local_key_;
    }
    auto key_it = headers_lower.find("x-quota-key");
    if (key_it == headers_lower.end() || !is_valid_hex_key(expected_key) ||
        !constant_time_equal(trim_ascii(key_it->second), expected_key)) {
        return {401, "unauthorized"};
    }

    JsonValue root;
    if (!JsonParser(body).parse(root) || !root.is_object()) {
        return {400, "invalid json"};
    }

    const auto* resource_metrics = root.find("resourceMetrics");
    if (!resource_metrics || !resource_metrics->is_array()) {
        return {400, "missing resourceMetrics"};
    }

    const std::int64_t now_sec = now_unix_sec > 0 ? now_unix_sec : current_unix_sec();
    OtlpIngestResult result{200, "ok", 0, 0, 0};

    std::lock_guard<std::mutex> lock(mu_);
    prune_locked(now_sec);

    for (const auto& rm : resource_metrics->as_array()) {
        const auto* scope_metrics = rm.find("scopeMetrics");
        if (!scope_metrics || !scope_metrics->is_array()) continue;

        for (const auto& sm : scope_metrics->as_array()) {
            const auto* metrics = sm.find("metrics");
            if (!metrics || !metrics->is_array()) continue;

            for (const auto& metric : metrics->as_array()) {
                const auto* name = metric.find("name");
                if (!name || !name->is_string() || name->as_string() != "claude_code.token.usage") {
                    continue;
                }
                const auto* sum = metric.find("sum");
                if (!sum || !sum->is_object()) continue;
                if (!is_delta_temporality(sum)) {
                    return {400, "only delta temporality is supported"};
                }
                const auto* data_points = sum->find("dataPoints");
                if (!data_points || !data_points->is_array()) continue;

                for (const auto& dp : data_points->as_array()) {
                    std::int64_t end_sec = 0;
                    if (!parse_unix_nano_to_sec(dp.find("timeUnixNano"), end_sec)) continue;
                    if (end_sec < now_sec - kMaxAgeSeconds || end_sec > now_sec + kFutureSkewSeconds) {
                        continue;
                    }

                    std::int64_t tokens = 0;
                    if (!parse_int64_field(dp.find("asInt"), tokens)) {
                        if (!parse_int64_field(dp.find("asDouble"), tokens)) continue;
                    }
                    if (tokens <= 0) continue;

                    std::string start_raw;
                    if (const auto* st = dp.find("startTimeUnixNano"); st) {
                        if (st->is_string()) start_raw = st->as_string();
                        else if (st->is_number()) start_raw = std::to_string(static_cast<long long>(st->as_number()));
                    }
                    std::string end_raw;
                    if (const auto* et = dp.find("timeUnixNano"); et) {
                        if (et->is_string()) end_raw = et->as_string();
                        else if (et->is_number()) end_raw = std::to_string(static_cast<long long>(et->as_number()));
                    }

                    const std::string dedupe_input =
                        name->as_string() + "|" + start_raw + "|" + end_raw + "|" +
                        std::to_string(tokens) + "|" + serialize_attrs_for_dedupe(dp.find("attributes"));
                    const std::string digest = compute_digest_hex(dedupe_input);

                    if (dedupe_.find(digest) != dedupe_.end()) {
                        ++result.duplicate_points;
                        continue;
                    }
                    if (dedupe_.size() >= kMaxHourlyDedupe) {
                        continue;
                    }

                    dedupe_.emplace(digest, end_sec);
                    const std::string date = format_local_date(end_sec);
                    daily_tokens_[date] += tokens;
                    result.accepted_tokens += tokens;
                    ++result.accepted_points;
                }
            }
        }
    }

    if (result.accepted_points > 0) {
        prune_locked(now_sec);
        save_state_locked();
    }

    return result;
}

std::vector<ipc::DailyUsage> OtlpReceiver::daily_summary() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ipc::DailyUsage> out;
    out.reserve(daily_tokens_.size());
    for (const auto& [date, tok] : daily_tokens_) {
        out.push_back(ipc::DailyUsage{date, tok});
    }
    return out;
}

void OtlpReceiver::clear() {
    std::lock_guard<std::mutex> lock(mu_);
    daily_tokens_.clear();
    dedupe_.clear();
    if (!data_dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove(data_dir_ / "usage-v1.json", ec);
    }
}

bool OtlpReceiver::start(std::uint16_t port) {
    if (running_.load()) return true;
    if (!load_or_create_key()) return false;

    {
        std::lock_guard<std::mutex> lock(mu_);
        load_state_locked();
    }

#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
#endif

    NativeSocket sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == kInvalidSock) return false;

    int reuse = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_socket(sock);
        return false;
    }

    if (::listen(sock, 16) != 0) {
        close_socket(sock);
        return false;
    }

    sockaddr_in actual{};
    socklen_t actual_len = sizeof(actual);
    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&actual), &actual_len) == 0) {
        bound_port_.store(ntohs(actual.sin_port));
    } else {
        bound_port_.store(port);
    }

    listen_sock_ = static_cast<std::intptr_t>(sock);
    running_.store(true);
    server_thread_ = std::thread(&OtlpReceiver::serve_loop, this);
    return true;
}

void OtlpReceiver::stop() {
    if (!running_.exchange(false)) return;
    const auto sock = static_cast<NativeSocket>(listen_sock_);
    listen_sock_ = -1;
    close_socket(sock);
    if (server_thread_.joinable()) {
        server_thread_.join();
    }
    bound_port_.store(0);
#ifdef _WIN32
    WSACleanup();
#endif
}

void OtlpReceiver::serve_loop() {
    while (running_.load()) {
        const auto lsock = static_cast<NativeSocket>(listen_sock_);
        if (lsock == kInvalidSock) break;
        NativeSocket client = ::accept(lsock, nullptr, nullptr);
        if (client == kInvalidSock) {
            if (!running_.load()) break;
            continue;
        }
        handle_client_socket(static_cast<std::intptr_t>(client));
        close_socket(client);
    }
}

void OtlpReceiver::handle_client_socket(std::intptr_t raw_sock) {
    const auto client = static_cast<NativeSocket>(raw_sock);
#ifdef _WIN32
    DWORD timeout = kReceiveTimeoutMs;
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
    timeval tv{};
    tv.tv_sec = static_cast<long>(kReceiveTimeoutMs / 1000);
    tv.tv_usec = static_cast<long>((kReceiveTimeoutMs % 1000) * 1000);
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    auto send_response = [&](int status, std::string_view reason, std::string_view json_body) {
        std::ostringstream resp;
        resp << "HTTP/1.1 " << status << " " << reason << "\r\n"
             << "Content-Type: application/json\r\n"
             << "Content-Length: " << json_body.size() << "\r\n"
             << "Connection: close\r\n\r\n"
             << json_body;
        const std::string wire = resp.str();
        ::send(client, wire.data(), static_cast<int>(wire.size()), 0);
    };

    std::string raw;
    raw.reserve(4096);
    char buf[4096];
    std::size_t header_end = std::string::npos;
    std::size_t content_length = 0;

    while (raw.size() <= kMaxRequestBytes + 16384) {
        const auto n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
        if (header_end == std::string::npos) {
            header_end = raw.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                const std::string_view hdrs(raw.data(), header_end);
                std::size_t pos = hdrs.find("\r\n");
                while (pos != std::string_view::npos) {
                    const std::size_t next = hdrs.find("\r\n", pos + 2);
                    const std::string_view line = (next == std::string_view::npos)
                                                      ? hdrs.substr(pos + 2)
                                                      : hdrs.substr(pos + 2, next - pos - 2);
                    const std::size_t colon = line.find(':');
                    if (colon != std::string_view::npos) {
                        const std::string k = to_lower_ascii(trim_ascii(line.substr(0, colon)));
                        const std::string v = trim_ascii(line.substr(colon + 1));
                        if (k == "content-length") {
                            content_length = static_cast<std::size_t>(std::strtoull(v.c_str(), nullptr, 10));
                            if (content_length > kMaxRequestBytes) {
                                send_response(413, "Payload Too Large", "{\"error\":\"payload too large\"}");
                                return;
                            }
                        } else if (k == "transfer-encoding" && to_lower_ascii(v).find("chunked") != std::string::npos) {
                            send_response(411, "Length Required", "{\"error\":\"chunked transfer unsupported\"}");
                            return;
                        }
                    }
                    pos = next;
                }
            }
        }
        if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
            break;
        }
    }

    if (header_end == std::string::npos) {
        send_response(400, "Bad Request", "{\"error\":\"incomplete headers\"}");
        return;
    }

    const std::string_view hdr_block(raw.data(), header_end);
    const std::size_t first_eol = hdr_block.find("\r\n");
    const std::string_view req_line = hdr_block.substr(0, first_eol);
    const std::size_t sp1 = req_line.find(' ');
    const std::size_t sp2 = (sp1 == std::string_view::npos) ? std::string_view::npos : req_line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        send_response(400, "Bad Request", "{\"error\":\"malformed request line\"}");
        return;
    }

    const std::string_view method = req_line.substr(0, sp1);
    const std::string_view path = req_line.substr(sp1 + 1, sp2 - sp1 - 1);

    std::map<std::string, std::string> headers;
    std::size_t pos = first_eol;
    while (pos != std::string_view::npos) {
        const std::size_t next = hdr_block.find("\r\n", pos + 2);
        const std::string_view line = (next == std::string_view::npos)
                                          ? hdr_block.substr(pos + 2)
                                          : hdr_block.substr(pos + 2, next - pos - 2);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            headers[to_lower_ascii(trim_ascii(line.substr(0, colon)))] = trim_ascii(line.substr(colon + 1));
        }
        pos = next;
    }

    const std::string_view body(raw.data() + header_end + 4,
                                std::min(content_length, raw.size() - (header_end + 4)));
    const OtlpIngestResult res = handle_http_request(method, path, headers, body);
    const char* reason = (res.http_status == 200) ? "OK" : "Error";
    send_response(res.http_status, reason,
                  res.http_status == 200 ? "{}" : "{\"error\":\"" + res.message + "\"}");
}

}  // namespace quota
