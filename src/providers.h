#pragma once

#include "ipc_protocol.h"

#include <array>
#include <string>

namespace quota {

// Manages the 4 quota data sources:
//   0: Codex (local official client login)
//   1: Claude Code (local OTLP daily token aggregation + relay link)
//   2: Antigravity (`agy usage --json`)
//   3: DeepSeek (official API balance via WinHTTP + Windows Credential Manager)
class ProviderManager {
public:
    ProviderManager() = default;

    void refresh_all();
    void refresh_one(ipc::ProviderId id);

    bool save_deepseek_key(const std::string& api_key);
    bool delete_deepseek_key();
    bool has_deepseek_key() const { return has_key_; }

    const std::array<ipc::ProviderState, 4>& states() const { return states_; }

private:
    std::array<ipc::ProviderState, 4> states_{};
    bool has_key_{false};
};

}  // namespace quota
