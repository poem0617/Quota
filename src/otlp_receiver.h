#pragma once

#include "ipc_protocol.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace quota {

struct OtlpIngestResult {
    int http_status{200};
    std::string message;
    std::int64_t accepted_tokens{0};
    std::size_t accepted_points{0};
    std::size_t duplicate_points{0};
};

// Local OTLP HTTP/JSON delta metrics receiver for Claude Code (see Usage.md):
// - Binds strictly to 127.0.0.1:49318 (POST /v1/metrics)
// - Authenticates via 64-hex random key in %LOCALAPPDATA%\QuotaMonitor\usage-key.txt (x-quota-key header)
// - Limits: 1 MiB max body, 3s receive timeout, recent 1h window, 8192 dedupe digests/hour
// - Persists 7-day daily totals + dedupe digests to %LOCALAPPDATA%\QuotaMonitor\usage-v1.json
class OtlpReceiver {
public:
    static constexpr std::uint16_t kDefaultPort = 49318;
    static constexpr std::size_t kMaxRequestBytes = 1024 * 1024;
    static constexpr std::uint32_t kReceiveTimeoutMs = 3000;
    static constexpr std::size_t kMaxHourlyDedupe = 8192;
    static constexpr std::size_t kMaxDailyDays = 7;
    static constexpr std::int64_t kMaxAgeSeconds = 3600;
    static constexpr std::int64_t kFutureSkewSeconds = 300;

    OtlpReceiver() = default;
    ~OtlpReceiver() { stop(); }

    OtlpReceiver(const OtlpReceiver&) = delete;
    OtlpReceiver& operator=(const OtlpReceiver&) = delete;

    // Configure storage directory (e.g. %LOCALAPPDATA%\QuotaMonitor) and optional fixed key (for tests).
    void set_data_dir(std::filesystem::path dir);
    void set_key_for_testing(std::string hex_key);

    // Start/stop local 127.0.0.1 HTTP listener. Pass port=0 to let OS pick an ephemeral port (tests).
    bool start(std::uint16_t port = kDefaultPort);
    void stop();

    bool is_running() const { return running_.load(); }
    std::uint16_t bound_port() const { return bound_port_.load(); }
    std::string local_key() const;

    // Pure HTTP/JSON ingestion entrypoint (also callable directly in unit tests).
    OtlpIngestResult handle_http_request(
        std::string_view method,
        std::string_view path,
        const std::map<std::string, std::string>& headers_lower,
        std::string_view body,
        std::int64_t now_unix_sec = 0);

    // Returns up to 7 most recent daily totals sorted ascending by date (YYYY-MM-DD).
    std::vector<ipc::DailyUsage> daily_summary() const;

    // Clears in-memory totals/dedupe state and removes usage-v1.json if configured.
    void clear();

    // Generates a cryptographically strong 64-character lowercase hex key.
    static std::string generate_hex_key();
    static bool is_valid_hex_key(std::string_view key);
    static bool constant_time_equal(std::string_view a, std::string_view b);

private:
    bool load_or_create_key();
    void load_state_locked();
    void save_state_locked() const;
    void prune_locked(std::int64_t now_unix_sec);
    void serve_loop();
    void handle_client_socket(std::intptr_t client_sock);

    mutable std::mutex mu_;
    std::filesystem::path data_dir_;
    std::string local_key_;
    std::map<std::string, std::int64_t> daily_tokens_;         // YYYY-MM-DD -> tokens
    std::unordered_map<std::string, std::int64_t> dedupe_;     // digest -> event unix sec

    std::atomic<bool> running_{false};
    std::atomic<std::uint16_t> bound_port_{0};
    std::intptr_t listen_sock_{-1};
    std::thread server_thread_;
};

}  // namespace quota
