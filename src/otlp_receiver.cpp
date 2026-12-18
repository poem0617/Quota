#include "otlp_receiver.h"

namespace quota {

bool OtlpReceiver::start(std::uint16_t port) {
    if (running_) return true;
    port_ = port;
    // TODO:
    // 1. Generate/load 64-char hex key via BCryptGenRandom -> %LOCALAPPDATA%\QuotaMonitor\usage-key.txt
    // 2. Bind Winsock TCP listener strictly to 127.0.0.1:port_
    // 3. Accept HTTP POST /v1/metrics, validate x-quota-key, parse uncompressed OTLP JSON delta metrics
    // 4. Deduplicate and persist 7-day daily totals to usage-v1.json
    running_ = true;
    return true;
}

void OtlpReceiver::stop() {
    if (!running_) return;
    running_ = false;
}

}  // namespace quota
