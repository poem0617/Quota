#pragma once

#include "ipc_protocol.h"
#include "json_mini.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quota::aliyun {

namespace detail {

inline std::uint32_t rol32(std::uint32_t v, unsigned int n) {
    return (v << n) | (v >> (32u - n));
}

inline std::array<std::uint8_t, 20> sha1(std::string_view input) {
    std::vector<std::uint8_t> msg(input.begin(), input.end());
    const std::uint64_t bit_len = static_cast<std::uint64_t>(msg.size()) * 8ULL;
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0x00u);
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }

    std::uint32_t h0 = 0x67452301u;
    std::uint32_t h1 = 0xEFCDAB89u;
    std::uint32_t h2 = 0x98BADCFEu;
    std::uint32_t h3 = 0x10325476u;
    std::uint32_t h4 = 0xC3D2E1F0u;

    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64u) {
        std::uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            const std::size_t o = chunk + static_cast<std::size_t>(i) * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[o]) << 24) |
                   (static_cast<std::uint32_t>(msg[o + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[o + 2]) << 8) |
                   static_cast<std::uint32_t>(msg[o + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const std::uint32_t temp = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    std::array<std::uint8_t, 20> digest{};
    const std::uint32_t hs[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        digest[i * 4 + 0] = static_cast<std::uint8_t>((hs[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((hs[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((hs[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(hs[i] & 0xFFu);
    }
    return digest;
}

inline std::array<std::uint8_t, 20> hmac_sha1(std::string_view key, std::string_view message) {
    std::array<std::uint8_t, 64> k_pad{};
    if (key.size() > 64u) {
        const auto hk = sha1(key);
        std::memcpy(k_pad.data(), hk.data(), hk.size());
    } else {
        std::memcpy(k_pad.data(), key.data(), key.size());
    }

    std::string inner(64u + message.size(), '\0');
    for (std::size_t i = 0; i < 64u; ++i) inner[i] = static_cast<char>(k_pad[i] ^ 0x36u);
    std::memcpy(inner.data() + 64u, message.data(), message.size());
    const auto inner_hash = sha1(inner);

    std::string outer(64u + 20u, '\0');
    for (std::size_t i = 0; i < 64u; ++i) outer[i] = static_cast<char>(k_pad[i] ^ 0x5Cu);
    std::memcpy(outer.data() + 64u, inner_hash.data(), 20u);
    return sha1(outer);
}

inline std::string base64_encode(const std::uint8_t* data, std::size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < len; i += 3u) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(data[i]) << 16) |
            ((i + 1u < len ? static_cast<std::uint32_t>(data[i + 1u]) : 0u) << 8) |
            (i + 2u < len ? static_cast<std::uint32_t>(data[i + 2u]) : 0u);
        out.push_back(kTab[(v >> 18) & 0x3Fu]);
        out.push_back(kTab[(v >> 12) & 0x3Fu]);
        out.push_back(i + 1u < len ? kTab[(v >> 6) & 0x3Fu] : '=');
        out.push_back(i + 2u < len ? kTab[v & 0x3Fu] : '=');
    }
    return out;
}

}  // namespace detail

// RFC 3986 percent-encoding required by Aliyun OpenAPI RPC signing.
inline std::string percent_encode(std::string_view s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3u);
    for (unsigned char c : s) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0Fu]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

inline std::string format_utc_iso8601(std::int64_t unix_sec) {
    std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &tt);
#else
    gmtime_r(&tt, &tm_utc);
#endif
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                  tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
    return std::string(buf);
}

// Builds a signed HTTPS GET URL for Aliyun BSS OpenAPI (https://business.aliyuncs.com/?...).
inline std::string build_signed_bss_url(std::string_view access_key_id,
                                        std::string_view access_key_secret,
                                        std::string_view action,
                                        std::int64_t unix_sec,
                                        std::string_view nonce,
                                        const std::map<std::string, std::string>& extra_params = {}) {
    std::map<std::string, std::string> params = extra_params;
    params["AccessKeyId"] = std::string(access_key_id);
    params["Action"] = std::string(action);
    params["Format"] = "JSON";
    params["SignatureMethod"] = "HMAC-SHA1";
    params["SignatureNonce"] = std::string(nonce);
    params["SignatureVersion"] = "1.0";
    params["Timestamp"] = format_utc_iso8601(unix_sec);
    params["Version"] = "2017-12-14";

    std::string canonical_query;
    for (const auto& [k, v] : params) {
        if (!canonical_query.empty()) canonical_query.push_back('&');
        canonical_query.append(percent_encode(k));
        canonical_query.push_back('=');
        canonical_query.append(percent_encode(v));
    }

    const std::string string_to_sign = "GET&%2F&" + percent_encode(canonical_query);
    const std::string hmac_key = std::string(access_key_secret) + "&";
    const auto mac = detail::hmac_sha1(hmac_key, string_to_sign);
    const std::string sig = detail::base64_encode(mac.data(), mac.size());

    return "https://business.aliyuncs.com/?" + canonical_query + "&Signature=" + percent_encode(sig);
}

// Parses Aliyun QueryCashCoupons response -> sums Balance of all coupons (e.g. 300元 student voucher).
inline bool parse_cash_coupons_json(std::string_view json_text, double& out_total_balance, int& out_count) {
    json::Value root;
    if (!json::parse(json_text, root) || !root.is_object()) return false;
    const auto* data = root.find("Data");
    if (!data || !data->is_object()) return false;
    const auto* list = data->find("CashCoupon");
    if (!list || !list->is_array()) return false;

    double total = 0.0;
    int count = 0;
    for (const auto& item : list->as_array()) {
        if (!item.is_object()) continue;
        double bal = 0.0;
        if (json::as_double(item.find("Balance"), bal) && bal >= 0.0) {
            total += bal;
            ++count;
        }
    }
    out_total_balance = total;
    out_count = count;
    return true;
}

// Parses Aliyun QueryAccountBalance response -> AvailableAmount (supports comma-formatted strings like "1,234.56").
inline bool parse_account_balance_json(std::string_view json_text, double& out_balance, std::string& out_currency) {
    json::Value root;
    if (!json::parse(json_text, root) || !root.is_object()) return false;
    const auto* data = root.find("Data");
    if (!data || !data->is_object()) return false;
    const auto* amt = data->find("AvailableAmount");
    if (!amt) return false;

    double val = 0.0;
    if (amt->is_string()) {
        std::string cleaned;
        for (char c : amt->as_string()) {
            if (c != ',') cleaned.push_back(c);
        }
        json::Value tmp;
        tmp.data = cleaned;
        if (!json::as_double(&tmp, val)) return false;
    } else if (!json::as_double(amt, val)) {
        return false;
    }

    out_balance = val;
    if (const auto* cur = data->find("Currency"); cur && cur->is_string() && !cur->as_string().empty()) {
        out_currency = cur->as_string();
    } else {
        out_currency = "CNY";
    }
    return true;
}

}  // namespace quota::aliyun
