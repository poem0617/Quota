#include "prefs_store.h"

#include "json_mini.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace quota {

bool PrefsStore::is_valid_edge(std::string_view edge) {
    return edge == "left" || edge == "right" || edge == "top" || edge == "bottom";
}

bool PrefsStore::set_edge(std::string_view edge) {
    if (!is_valid_edge(edge)) return false;
    placement_.edge = std::string(edge);
    return true;
}

void PrefsStore::set_anchor(double anchor) {
    if (!std::isfinite(anchor)) return;
    placement_.anchor = std::max(0.0, std::min(1.0, anchor));
}

bool PrefsStore::apply_prefs_message(std::string_view utf8_json) {
    json::Value root;
    if (!json::parse(utf8_json, root) || !root.is_object()) return false;

    if (const auto* v = root.find("wide"); v && v->is_bool()) prefs_.wide = v->as_bool();
    if (const auto* v = root.find("used"); v && v->is_bool()) prefs_.used = v->as_bool();
    if (const auto* v = root.find("topmost"); v && v->is_bool()) prefs_.topmost = v->as_bool();
    if (const auto* v = root.find("alerts"); v && v->is_bool()) prefs_.alerts = v->as_bool();
    if (const auto* v = root.find("approvalPopups"); v && v->is_bool()) prefs_.approval_popups = v->as_bool();
    if (const auto* v = root.find("autostart"); v && v->is_bool()) prefs_.autostart = v->as_bool();
    if (const auto* v = root.find("claudeSub"); v && v->is_bool()) prefs_.claude_sub_enabled = v->as_bool();
    if (const auto* v = root.find("claudeRelayEnabled"); v && v->is_bool()) prefs_.claude_relay_enabled = v->as_bool();

    if (const auto* arr = root.find("order"); arr && arr->is_array() && arr->as_array().size() == 4) {
        std::vector<int> next;
        std::array<bool, 4> seen{};
        bool ok = true;
        for (const auto& item : arr->as_array()) {
            std::int64_t idx = -1;
            if (!json::as_int64(&item, idx) || idx < 0 || idx >= 4 || seen[static_cast<std::size_t>(idx)]) {
                ok = false;
                break;
            }
            seen[static_cast<std::size_t>(idx)] = true;
            next.push_back(static_cast<int>(idx));
        }
        if (ok) prefs_.order = std::move(next);
    }

    if (const auto* arr = root.find("hidden"); arr && arr->is_array()) {
        std::vector<int> next;
        for (const auto& item : arr->as_array()) {
            std::int64_t idx = -1;
            if (json::as_int64(&item, idx) && idx >= 0 && idx < 4) {
                if (std::find(next.begin(), next.end(), static_cast<int>(idx)) == next.end()) {
                    next.push_back(static_cast<int>(idx));
                }
            }
        }
        prefs_.hidden = std::move(next);
    }

    if (const auto* arr = root.find("groups"); arr && arr->is_array() && arr->as_array().size() == 4) {
        std::vector<std::string> next;
        next.reserve(4);
        for (const auto& item : arr->as_array()) {
            next.push_back(item.is_string() ? item.as_string() : "");
        }
        prefs_.groups = std::move(next);
    }

    if (const auto* e = root.find("edge"); e && e->is_string()) {
        set_edge(e->as_string());
    }
    double a = 0.0;
    if (json::as_double(root.find("anchor"), a)) {
        set_anchor(a);
    }

    return true;
}

bool PrefsStore::load() {
    if (data_dir_.empty()) return false;
    std::ifstream in(data_dir_ / "prefs.json");
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    return apply_prefs_message(ss.str());
}

bool PrefsStore::save() const {
    if (data_dir_.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(data_dir_, ec);

    const auto tmp = data_dir_ / "prefs.json.tmp";
    const auto dst = data_dir_ / "prefs.json";
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return false;

    char anchor_buf[32]{};
    std::snprintf(anchor_buf, sizeof(anchor_buf), "%.4f", placement_.anchor);

    out << "{\n"
        << "  \"wide\": " << (prefs_.wide ? "true" : "false") << ",\n"
        << "  \"used\": " << (prefs_.used ? "true" : "false") << ",\n"
        << "  \"topmost\": " << (prefs_.topmost ? "true" : "false") << ",\n"
        << "  \"alerts\": " << (prefs_.alerts ? "true" : "false") << ",\n"
        << "  \"approvalPopups\": " << (prefs_.approval_popups ? "true" : "false") << ",\n"
        << "  \"autostart\": " << (prefs_.autostart ? "true" : "false") << ",\n"
        << "  \"claudeSub\": " << (prefs_.claude_sub_enabled ? "true" : "false") << ",\n"
        << "  \"claudeRelayEnabled\": " << (prefs_.claude_relay_enabled ? "true" : "false") << ",\n"
        << "  \"edge\": " << json::escape_string(placement_.edge) << ",\n"
        << "  \"anchor\": " << anchor_buf << ",\n"
        << "  \"order\": [";
    for (std::size_t i = 0; i < prefs_.order.size(); ++i) {
        if (i > 0) out << ", ";
        out << prefs_.order[i];
    }
    out << "],\n  \"hidden\": [";
    for (std::size_t i = 0; i < prefs_.hidden.size(); ++i) {
        if (i > 0) out << ", ";
        out << prefs_.hidden[i];
    }
    out << "],\n  \"groups\": [";
    for (std::size_t i = 0; i < prefs_.groups.size(); ++i) {
        if (i > 0) out << ", ";
        out << json::escape_string(prefs_.groups[i]);
    }
    out << "]\n}\n";
    out.close();

    std::filesystem::rename(tmp, dst, ec);
    return !ec;
}

std::string PrefsStore::serialize_prefs_message() const {
    std::ostringstream ss;
    ss << "{\"type\":\"prefs\""
       << ",\"wide\":" << (prefs_.wide ? "true" : "false")
       << ",\"used\":" << (prefs_.used ? "true" : "false")
       << ",\"topmost\":" << (prefs_.topmost ? "true" : "false")
       << ",\"alerts\":" << (prefs_.alerts ? "true" : "false")
       << ",\"approvalPopups\":" << (prefs_.approval_popups ? "true" : "false")
       << ",\"autostart\":" << (prefs_.autostart ? "true" : "false")
       << ",\"claudeSub\":" << (prefs_.claude_sub_enabled ? "true" : "false")
       << ",\"claudeRelayEnabled\":" << (prefs_.claude_relay_enabled ? "true" : "false")
       << ",\"order\":[";
    for (std::size_t i = 0; i < prefs_.order.size(); ++i) {
        if (i > 0) ss << ",";
        ss << prefs_.order[i];
    }
    ss << "],\"hidden\":[";
    for (std::size_t i = 0; i < prefs_.hidden.size(); ++i) {
        if (i > 0) ss << ",";
        ss << prefs_.hidden[i];
    }
    ss << "],\"groups\":[";
    for (std::size_t i = 0; i < prefs_.groups.size(); ++i) {
        if (i > 0) ss << ",";
        ss << json::escape_string(prefs_.groups[i]);
    }
    ss << "]}";
    return ss.str();
}

std::string PrefsStore::serialize_place_message() const {
    char anchor_buf[32]{};
    std::snprintf(anchor_buf, sizeof(anchor_buf), "%.4f", placement_.anchor);
    return std::string("{\"type\":\"place\",\"edge\":") + json::escape_string(placement_.edge) +
           ",\"anchor\":" + anchor_buf + ",\"floating\":false}";
}

}  // namespace quota
