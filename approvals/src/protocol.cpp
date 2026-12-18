#include "approvals/protocol.h"

#include <algorithm>

namespace quota::approvals {

namespace {

bool is_bidi_codepoint(std::uint32_t cp) {
    return cp == 0x061C || cp == 0x200E || cp == 0x200F ||
           (cp >= 0x202A && cp <= 0x202E) ||
           (cp >= 0x2066 && cp <= 0x2069);
}

bool decode_next_utf8(std::string_view s, std::size_t& i, std::uint32_t& cp) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        cp = b0;
        i += 1;
        return true;
    }
    if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[i + 1]);
        cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        i += 2;
        return true;
    }
    if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[i + 1]);
        const auto b2 = static_cast<unsigned char>(s[i + 2]);
        cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        i += 3;
        return true;
    }
    if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
        const auto b1 = static_cast<unsigned char>(s[i + 1]);
        const auto b2 = static_cast<unsigned char>(s[i + 2]);
        const auto b3 = static_cast<unsigned char>(s[i + 3]);
        cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        i += 4;
        return true;
    }
    i += 1;
    return false;
}

}  // namespace

bool contains_bidi_control(std::string_view utf8) {
    std::size_t i = 0;
    while (i < utf8.size()) {
        std::uint32_t cp = 0;
        if (decode_next_utf8(utf8, i, cp) && is_bidi_codepoint(cp)) {
            return true;
        }
    }
    return false;
}

std::optional<Source> parse_source(std::string_view tag) {
    if (tag == "codex") return Source::Codex;
    if (tag == "claude") return Source::Claude;
    return std::nullopt;
}

std::string_view source_to_string(Source source) {
    switch (source) {
        case Source::Codex: return "codex";
        case Source::Claude: return "claude";
    }
    return "unknown";
}

bool validate_request(const ApprovalRequest& req, std::string* reason) {
    auto fail = [&](std::string_view msg) {
        if (reason) *reason = std::string(msg);
        return false;
    };

    if (req.id.empty()) return fail("missing request id");
    if (req.command.empty()) return fail("missing command");
    if (req.command.size() > kMaxCommandBytes) return fail("command exceeds maximum size");

    if (req.source == Source::Codex) {
        if (req.tool_name != "Bash") return fail("unsupported codex tool");
    } else if (req.source == Source::Claude) {
        if (req.tool_name != "Bash" && req.tool_name != "PowerShell") {
            return fail("unsupported claude tool");
        }
    }

    if (contains_bidi_control(req.command) || contains_bidi_control(req.cwd)) {
        return fail("bidirectional control character rejected");
    }

    return true;
}

bool ApprovalQueue::enqueue(ApprovalRequest req, std::string* reason) {
    if (!validate_request(req, reason)) return false;
    if (items_.size() >= max_size_) {
        if (reason) *reason = "approval queue is full";
        return false;
    }
    const bool dup = std::any_of(items_.begin(), items_.end(), [&](const ApprovalRequest& item) {
        return item.id == req.id;
    });
    if (dup) {
        if (reason) *reason = "duplicate request id";
        return false;
    }
    items_.push_back(std::move(req));
    return true;
}

bool ApprovalQueue::resolve(std::string_view id, bool allow, ApprovalDecision* out) {
    auto it = std::find_if(items_.begin(), items_.end(), [&](const ApprovalRequest& item) {
        return item.id == id;
    });
    if (it == items_.end()) return false;
    if (out) {
        out->id = it->id;
        out->allow = allow;
    }
    items_.erase(it);
    return true;
}

bool ApprovalQueue::remove(std::string_view id) {
    auto it = std::find_if(items_.begin(), items_.end(), [&](const ApprovalRequest& item) {
        return item.id == id;
    });
    if (it == items_.end()) return false;
    items_.erase(it);
    return true;
}

std::vector<ApprovalRequest> ApprovalQueue::snapshot() const {
    return items_;
}

}  // namespace quota::approvals
