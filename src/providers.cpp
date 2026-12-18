#include "providers.h"

namespace quota {

void ProviderManager::refresh_all() {
    refresh_one(ipc::ProviderId::Codex);
    refresh_one(ipc::ProviderId::ClaudeCode);
    refresh_one(ipc::ProviderId::Antigravity);
    refresh_one(ipc::ProviderId::DeepSeek);
}

void ProviderManager::refresh_one(ipc::ProviderId id) {
    const auto idx = static_cast<std::size_t>(id);
    if (idx >= states_.size()) return;
    states_[idx].busy = true;
    // TODO: Implement provider-specific collectors:
    // - Codex: read local official Codex client session/quota & daily logs
    // - ClaudeCode: read 7-day token summary from OtlpReceiver
    // - Antigravity: spawn `agy usage --json` and parse JSON metrics
    // - DeepSeek: query https://api.deepseek.com/user/balance via WinHTTP with CredMan key
    states_[idx].busy = false;
}

bool ProviderManager::save_deepseek_key(const std::string& api_key) {
    if (api_key.empty()) return false;
    // TODO: Persist in Windows Credential Manager (CredWriteW)
    has_key_ = true;
    return true;
}

bool ProviderManager::delete_deepseek_key() {
    // TODO: Delete from Windows Credential Manager (CredDeleteW)
    has_key_ = false;
    return true;
}

}  // namespace quota
