#pragma once

#include <cstdint>
#include <string>

namespace quota {

// Local OTLP HTTP/JSON delta metrics receiver for Claude Code (see Usage.md):
// - Binds strictly to 127.0.0.1:49318/v1/metrics
// - Authenticates via 64-hex random key in %LOCALAPPDATA%\QuotaMonitor\usage-key.txt (x-quota-key header)
// - Limits: 1 MiB max body, 3s receive timeout, recent 1h window, 8192 dedupe hashes/hour
// - Persists 7-day daily totals to %LOCALAPPDATA%\QuotaMonitor\usage-v1.json
class OtlpReceiver {
public:
    static constexpr std::uint16_t kDefaultPort = 49318;
    static constexpr std::size_t kMaxRequestBytes = 1024 * 1024;
    static constexpr std::uint32_t kReceiveTimeoutMs = 3000;
    static constexpr std::size_t kMaxHourlyDedupe = 8192;

    OtlpReceiver() = default;
    ~OtlpReceiver() { stop(); }

    bool start(std::uint16_t port = kDefaultPort);
    void stop();
    bool is_running() const { return running_; }

private:
    bool running_{false};
    std::uint16_t port_{kDefaultPort};
    std::string local_key_;
};

}  // namespace quota
