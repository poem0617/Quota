#include "app_window.h"
#include "approvals/protocol.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <string>
#include <vector>

namespace {

std::vector<std::string> get_args_utf8() {
    std::vector<std::string> args;
#ifdef _WIN32
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return args;
    for (int i = 0; i < argc; ++i) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            std::string s(static_cast<std::size_t>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), len, nullptr, nullptr);
            args.push_back(std::move(s));
        }
    }
    LocalFree(argv);
#endif
    return args;
}

}  // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const auto args = get_args_utf8();
    if (args.size() >= 3 && args[1] == "--hook") {
        const auto source = quota::approvals::parse_source(args[2]);
        if (!source) return 0;
        return quota::approvals::run_hook_cli(*source);
    }

    quota::AppWindow app(instance);
    if (!app.initialize()) {
        return 1;
    }
    return app.run_message_loop();
}
#else
int main() {
    return 0;
}
#endif
