#include "approvals/server.h"

#include <chrono>
#include <cstdio>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace quota::approvals {

namespace {

std::int64_t now_unix_sec() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

// Lightweight JSON string field extractor (avoids pulling external JSON deps into standalone approvals lib).
std::optional<std::string> extract_json_string_field(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string_view::npos) {
        pos += needle.size();
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            ++pos;
        }
        if (pos >= json.size() || json[pos] != ':') continue;
        ++pos;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            ++pos;
        }
        if (pos >= json.size() || json[pos] != '"') continue;
        ++pos;
        std::string out;
        while (pos < json.size()) {
            const char c = json[pos++];
            if (c == '"') return out;
            if (c == '\\' && pos < json.size()) {
                const char e = json[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<ApprovalRequest> parse_hook_payload(Source source,
                                                  std::string_view id,
                                                  std::string_view json_payload,
                                                  std::int64_t now_sec) {
    if (json_payload.empty() || json_payload.size() > kMaxPayloadBytes) return std::nullopt;
    if (contains_bidi_control(json_payload)) return std::nullopt;

    auto tool = extract_json_string_field(json_payload, "tool_name");
    if (!tool) tool = extract_json_string_field(json_payload, "tool");
    auto cmd = extract_json_string_field(json_payload, "command");
    auto cwd = extract_json_string_field(json_payload, "cwd");
    if (!cwd) cwd = extract_json_string_field(json_payload, "working_directory");

    if (!tool || !cmd) return std::nullopt;

    ApprovalRequest req;
    req.id = std::string(id);
    req.source = source;
    req.tool_name = std::move(*tool);
    req.command = std::move(*cmd);
    req.cwd = cwd.value_or("");
    req.created_at = now_sec > 0 ? now_sec : now_unix_sec();

    if (!validate_request(req)) return std::nullopt;
    return req;
}

std::string serialize_queue_message_json(const std::vector<ApprovalRequest>& queue,
                                         bool popup,
                                         bool initial) {
    std::ostringstream ss;
    ss << "{\"type\":\"queue\",\"popup\":" << (popup ? "true" : "false")
       << ",\"initial\":" << (initial ? "true" : "false")
       << ",\"queue\":[";
    for (std::size_t i = 0; i < queue.size(); ++i) {
        if (i > 0) ss << ",";
        const auto& q = queue[i];
        ss << "{\"id\":" << json_escape(q.id)
           << ",\"provider\":" << json_escape(source_to_string(q.source))
           << ",\"reason\":" << json_escape(q.tool_name)
           << ",\"cwd\":" << json_escape(q.cwd)
           << ",\"command\":" << json_escape(q.command) << "}";
    }
    ss << "]}";
    return ss.str();
}

void ApprovalServer::set_on_queue_changed(QueueChangedCallback cb) {
    std::lock_guard<std::mutex> lock(mu_);
    on_changed_ = std::move(cb);
}

std::vector<ApprovalRequest> ApprovalServer::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return queue_.snapshot();
}

bool ApprovalServer::start(std::string_view pipe_name) {
    if (running_.load()) return true;
    pipe_name_ = pipe_name.empty() ? std::string(kDefaultPipeName) : std::string(pipe_name);
    running_.store(true);
#ifdef _WIN32
    accept_thread_ = std::thread(&ApprovalServer::accept_loop, this);
#endif
    return true;
}

void ApprovalServer::stop() {
    if (!running_.exchange(false)) return;
#ifdef _WIN32
    // Wake up blocking ConnectNamedPipe by briefly connecting a dummy client.
    std::wstring wpipe(pipe_name_.begin(), pipe_name_.end());
    HANDLE wake = CreateFileW(wpipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);

    if (accept_thread_.joinable()) accept_thread_.join();

    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [id, h] : pending_pipes_) {
        HANDLE hp = reinterpret_cast<HANDLE>(h);
        if (hp && hp != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(hp);
            CloseHandle(hp);
        }
    }
    pending_pipes_.clear();
#endif
}

bool ApprovalServer::resolve(std::string_view id, bool allow) {
    ApprovalDecision decision;
    std::intptr_t pipe_handle = 0;
    QueueChangedCallback cb;
    std::vector<ApprovalRequest> snap;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!queue_.resolve(id, allow, &decision)) return false;
        auto it = pending_pipes_.find(decision.id);
        if (it != pending_pipes_.end()) {
            pipe_handle = it->second;
            pending_pipes_.erase(it);
        }
        snap = queue_.snapshot();
        cb = on_changed_;
    }

#ifdef _WIN32
    if (pipe_handle != 0) {
        HANDLE hp = reinterpret_cast<HANDLE>(pipe_handle);
        const char* msg = allow ? "allow\n" : "deny\n";
        DWORD written = 0;
        WriteFile(hp, msg, static_cast<DWORD>(std::char_traits<char>::length(msg)), &written, nullptr);
        FlushFileBuffers(hp);
        DisconnectNamedPipe(hp);
        CloseHandle(hp);
    }
#else
    (void)pipe_handle;
#endif

    if (cb) cb(snap, false);
    return true;
}

void ApprovalServer::accept_loop() {
#ifdef _WIN32
    std::wstring wpipe(pipe_name_.begin(), pipe_name_.end());
    while (running_.load()) {
        HANDLE hPipe = CreateNamedPipeW(
            wpipe.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            4096,
            static_cast<DWORD>(kMaxPayloadBytes),
            0,
            nullptr);
        if (hPipe == INVALID_HANDLE_VALUE) break;

        BOOL connected = ConnectNamedPipe(hPipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!connected || !running_.load()) {
            CloseHandle(hPipe);
            continue;
        }

        std::thread(&ApprovalServer::handle_client, this, reinterpret_cast<std::intptr_t>(hPipe)).detach();
    }
#endif
}

void ApprovalServer::handle_client(std::intptr_t raw_handle) {
#ifdef _WIN32
    HANDLE hPipe = reinterpret_cast<HANDLE>(raw_handle);
    std::string wire;
    wire.reserve(4096);
    char buf[4096];
    DWORD read_bytes = 0;

    // Read "<source>\n<json_payload>\n"
    while (wire.size() <= kMaxPayloadBytes + 64) {
        if (!ReadFile(hPipe, buf, sizeof(buf), &read_bytes, nullptr) || read_bytes == 0) break;
        wire.append(buf, read_bytes);
        const auto first_nl = wire.find('\n');
        if (first_nl != std::string::npos && wire.find('\n', first_nl + 1) != std::string::npos) {
            break;
        }
    }

    const auto nl1 = wire.find('\n');
    if (nl1 == std::string::npos) {
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    const auto source = parse_source(std::string_view(wire).substr(0, nl1));
    std::string_view payload = std::string_view(wire).substr(nl1 + 1);
    while (!payload.empty() && (payload.back() == '\n' || payload.back() == '\r')) {
        payload.remove_suffix(1);
    }

    const std::string req_id = "req-" + std::to_string(next_id_.fetch_add(1));
    auto parsed = source ? parse_hook_payload(*source, req_id, payload) : std::nullopt;
    if (!parsed) {
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    QueueChangedCallback cb;
    std::vector<ApprovalRequest> snap;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!queue_.enqueue(*parsed)) {
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);
            return;
        }
        pending_pipes_[parsed->id] = raw_handle;
        snap = queue_.snapshot();
        cb = on_changed_;
    }

    if (cb) cb(snap, true);
#else
    (void)raw_handle;
#endif
}

}  // namespace quota::approvals
