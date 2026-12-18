#include "approvals/protocol.h"
#include "approvals/server.h"

#include <cassert>
#include <iostream>
#include <string>

using namespace quota::approvals;

int main() {
    // 1. Source parsing
    assert(parse_source("codex") == Source::Codex);
    assert(parse_source("claude") == Source::Claude);
    assert(!parse_source("other").has_value());

    // 2. Valid Codex Bash request
    ApprovalQueue queue(2);
    std::string reason;
    ApprovalRequest r1{
        .id = "req-1",
        .source = Source::Codex,
        .tool_name = "Bash",
        .cwd = "C:/Projects/Quota",
        .command = "git status",
        .created_at = 1700000000,
    };
    assert(queue.enqueue(r1, &reason));
    assert(queue.size() == 1);

    // 3. Reject unsupported Codex tool
    ApprovalRequest bad_tool = r1;
    bad_tool.id = "req-bad-tool";
    bad_tool.tool_name = "PowerShell";
    assert(!queue.enqueue(bad_tool, &reason));

    // 4. Allow Claude PowerShell tool
    ApprovalRequest r2{
        .id = "req-2",
        .source = Source::Claude,
        .tool_name = "PowerShell",
        .cwd = "C:\\Projects\\Quota",
        .command = "Get-ChildItem",
        .created_at = 1700000001,
    };
    assert(queue.enqueue(r2, &reason));
    assert(queue.size() == 2);

    // 5. Reject when queue is full
    ApprovalRequest r3 = r2;
    r3.id = "req-3";
    assert(!queue.enqueue(r3, &reason));

    // 6. Reject bidirectional control character (U+202E RLO = E2 80 AE)
    ApprovalRequest bidi = r1;
    bidi.id = "req-bidi";
    bidi.command = "echo \xE2\x80\xAEhello";
    assert(contains_bidi_control(bidi.command));
    assert(!validate_request(bidi, &reason));

    // 7. Resolve request once; duplicate resolution must fail
    ApprovalDecision decision;
    assert(queue.resolve("req-1", true, &decision));
    assert(decision.id == "req-1" && decision.allow);
    assert(!queue.resolve("req-1", false, &decision));
    assert(queue.size() == 1);

    // 8. Hook decision JSON formatting
    assert(format_hook_decision_json(Source::Codex, true).find("\"allow\"") != std::string::npos);
    assert(format_hook_decision_json(Source::Claude, false).find("\"deny\"") != std::string::npos);
    assert(format_hook_decision_json(Source::Claude, true).find("PermissionRequest") != std::string::npos);

    // 9. Hook payload parsing & UI queue JSON serialization
    const std::string hook_json = R"({"tool_name":"Bash","cwd":"C:/Projects/Quota","tool_input":{"command":"git diff"}})";
    auto parsed = parse_hook_payload(Source::Codex, "req-99", hook_json, 1700000100);
    assert(parsed.has_value());
    assert(parsed->tool_name == "Bash");
    assert(parsed->command == "git diff");
    assert(parsed->cwd == "C:/Projects/Quota");

    const std::string queue_msg = serialize_queue_message_json({*parsed}, true, false);
    assert(queue_msg.find("\"type\":\"queue\"") != std::string::npos);
    assert(queue_msg.find("\"provider\":\"codex\"") != std::string::npos);
    assert(queue_msg.find("\"reason\":\"Bash\"") != std::string::npos);
    assert(queue_msg.find("\"command\":\"git diff\"") != std::string::npos);

    std::cout << "approvals_test: all assertions passed\n";
    return 0;
}
