#pragma once

#include "ipc_protocol.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace quota {

struct WindowPlacement {
    std::string edge{"right"};  // "left", "right", "top", "bottom"
    double anchor{0.5};
};

// Loads, validates, updates, and persists user preferences & dock placement
// in %LOCALAPPDATA%\QuotaMonitor\prefs.json.
class PrefsStore {
public:
    void set_data_dir(std::filesystem::path dir) { data_dir_ = std::move(dir); }

    bool load();
    bool save() const;

    // Applies fields from an incoming UI `prefs` JSON message.
    bool apply_prefs_message(std::string_view utf8_json);
    bool set_edge(std::string_view edge);
    void set_anchor(double anchor);
    void set_autostart(bool enabled) { prefs_.autostart = enabled; }

    const ipc::UserPrefs& prefs() const { return prefs_; }
    const WindowPlacement& placement() const { return placement_; }

    // Exact Host -> UI JSON messages consumed by ui/index.html `receive(m)`.
    std::string serialize_prefs_message() const;
    std::string serialize_place_message() const;

    static bool is_valid_edge(std::string_view edge);

private:
    std::filesystem::path data_dir_;
    ipc::UserPrefs prefs_{};
    WindowPlacement placement_{};
};

}  // namespace quota
