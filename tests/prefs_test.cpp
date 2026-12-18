#include "json_mini.h"
#include "prefs_store.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>

using namespace quota;

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "quota_prefs_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);

    PrefsStore store;
    store.set_data_dir(tmp);

    // Defaults
    assert(store.placement().edge == "right");
    assert(std::fabs(store.placement().anchor - 0.5) < 1e-6);
    assert(store.prefs().topmost == true);

    // Apply UI prefs message
    const std::string msg = R"({
      "type": "prefs",
      "wide": true,
      "used": true,
      "topmost": false,
      "alerts": false,
      "approvalPopups": false,
      "order": [3, 2, 1, 0],
      "hidden": [1],
      "groups": ["5h", "", "pro", "api"]
    })";
    assert(store.apply_prefs_message(msg));
    assert(store.set_edge("left"));
    assert(!store.set_edge("diagonal"));
    store.set_anchor(0.25);
    assert(store.save());

    // Reload from prefs.json
    PrefsStore reloaded;
    reloaded.set_data_dir(tmp);
    assert(reloaded.load());
    assert(reloaded.prefs().wide == true);
    assert(reloaded.prefs().used == true);
    assert(reloaded.prefs().topmost == false);
    assert(reloaded.prefs().approval_popups == false);
    assert(reloaded.prefs().order == (std::vector<int>{3, 2, 1, 0}));
    assert(reloaded.prefs().hidden == (std::vector<int>{1}));
    assert(reloaded.prefs().groups[2] == "pro");
    assert(reloaded.placement().edge == "left");
    assert(std::fabs(reloaded.placement().anchor - 0.25) < 1e-3);

    // Verify serialized messages parse as valid JSON matching ui/index.html schema
    json::Value pjson, pljson;
    assert(json::parse(reloaded.serialize_prefs_message(), pjson) && pjson.find("type")->as_string() == "prefs");
    assert(json::parse(reloaded.serialize_place_message(), pljson) && pljson.find("type")->as_string() == "place");
    assert(pljson.find("edge")->as_string() == "left");

    std::filesystem::remove_all(tmp, ec);
    std::cout << "prefs_test: all assertions passed\n";
    return 0;
}
