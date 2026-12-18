#include "otlp_receiver.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace quota;

namespace {

std::string make_otlp_payload(std::int64_t end_sec, std::int64_t input_tok, std::int64_t output_tok,
                              const std::string& temporality = "1") {
    const std::string ns = std::to_string(end_sec * 1'000'000'000LL);
    const std::string start_ns = std::to_string((end_sec - 60) * 1'000'000'000LL);
    std::ostringstream ss;
    ss << R"({"resourceMetrics":[{"scopeMetrics":[{"metrics":[{"name":"claude_code.token.usage","sum":{"aggregationTemporality":)"
       << temporality << R"(,"dataPoints":[{"startTimeUnixNano":")" << start_ns
       << R"(","timeUnixNano":")" << ns << R"(","asInt":")" << input_tok
       << R"(","attributes":[{"key":"type","value":{"stringValue":"input"}}]},{"startTimeUnixNano":")"
       << start_ns << R"(","timeUnixNano":")" << ns << R"(","asInt":)" << output_tok
       << R"(,"attributes":[{"key":"type","value":{"stringValue":"output"}}]}]}}]}]}]})";
    return ss.str();
}

std::string http_post_localhost(std::uint16_t port, const std::string& key, const std::string& body) {
#ifdef _WIN32
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(s != INVALID_SOCKET);
#else
    int s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(s >= 0);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    assert(::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    std::ostringstream req;
    req << "POST /v1/metrics HTTP/1.1\r\n"
        << "Host: 127.0.0.1:" << port << "\r\n"
        << "Content-Type: application/json\r\n"
        << "x-quota-key: " << key << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    const std::string wire = req.str();
    assert(::send(s, wire.data(), static_cast<int>(wire.size()), 0) == static_cast<int>(wire.size()));

    std::string resp;
    char buf[1024];
    for (;;) {
        const auto n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<std::size_t>(n));
    }
#ifdef _WIN32
    ::closesocket(s);
#else
    ::close(s);
#endif
    return resp;
}

}  // namespace

int main() {
    const std::int64_t now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

    // 1. Key format & constant-time compare
    const std::string key = OtlpReceiver::generate_hex_key();
    assert(OtlpReceiver::is_valid_hex_key(key));
    assert(OtlpReceiver::constant_time_equal(key, key));
    assert(!OtlpReceiver::constant_time_equal(key, "deadbeef"));

    // 2. Direct HTTP/JSON ingestion tests
    const auto tmp_dir = std::filesystem::temp_directory_path() / "quota_otlp_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    OtlpReceiver rx;
    rx.set_data_dir(tmp_dir);
    rx.set_key_for_testing(key);

    const std::string payload = make_otlp_payload(now - 30, 1200, 350);

    // Reject wrong method, wrong path, missing key, gzip encoding
    assert(rx.handle_http_request("GET", "/v1/metrics", {}, "", now).http_status == 405);
    assert(rx.handle_http_request("POST", "/wrong", {{"x-quota-key", key}}, payload, now).http_status == 404);
    assert(rx.handle_http_request("POST", "/v1/metrics", {}, payload, now).http_status == 401);
    assert(rx.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}, {"content-encoding", "gzip"}}, payload, now).http_status == 415);

    // Reject cumulative temporality (2)
    const std::string cum_payload = make_otlp_payload(now - 30, 100, 50, "2");
    assert(rx.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, cum_payload, now).http_status == 400);

    // Accept valid delta payload
    const auto r1 = rx.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, payload, now);
    assert(r1.http_status == 200);
    assert(r1.accepted_points == 2);
    assert(r1.accepted_tokens == 1550);

    // Duplicate submission must be deduplicated
    const auto r2 = rx.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, payload, now);
    assert(r2.http_status == 200);
    assert(r2.accepted_points == 0);
    assert(r2.duplicate_points == 2);

    // Stale metric (> 1h old) must be ignored
    const std::string old_payload = make_otlp_payload(now - 4000, 999, 1);
    const auto r3 = rx.handle_http_request("POST", "/v1/metrics", {{"x-quota-key", key}}, old_payload, now);
    assert(r3.http_status == 200);
    assert(r3.accepted_tokens == 0);

    // Verify daily summary & persistence on disk
    auto summary = rx.daily_summary();
    assert(summary.size() == 1);
    assert(summary[0].tokens == 1550);
    assert(std::filesystem::exists(tmp_dir / "usage-v1.json"));

    // 3. End-to-end loopback TCP server + state reload test
    OtlpReceiver rx2;
    rx2.set_data_dir(tmp_dir);
    assert(rx2.start(0));
    assert(rx2.bound_port() > 0);
    assert(std::filesystem::exists(tmp_dir / "usage-key.txt"));

    // Reloaded state should already have 1550 tokens
    assert(rx2.daily_summary().size() == 1);
    assert(rx2.daily_summary()[0].tokens == 1550);

    // Send a new delta batch over real 127.0.0.1 TCP socket
    const std::string live_payload = make_otlp_payload(now - 5, 400, 50);
    const std::string http_resp = http_post_localhost(rx2.bound_port(), rx2.local_key(), live_payload);
    assert(http_resp.find("HTTP/1.1 200 OK") == 0);
    assert(rx2.daily_summary()[0].tokens == 2000);

    rx2.stop();
    std::filesystem::remove_all(tmp_dir, ec);

    std::cout << "otlp_test: all assertions passed\n";
    return 0;
}
