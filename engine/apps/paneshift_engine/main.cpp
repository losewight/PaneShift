#include "paneshift/core/engine_controller.hpp"
#include "win_clock_mmcss.hpp"
#include "win_ipc_server.hpp"
#include "win_paths.hpp"
#include "win_presenter.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

namespace {

HANDLE g_shutdown_event = nullptr;

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrl_type) {
    switch (ctrl_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        if (g_shutdown_event != nullptr) {
            ::SetEvent(g_shutdown_event);
        }
        return TRUE;
    default:
        return FALSE;
    }
}

std::string ToLowerAscii(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool IsForbiddenTokenFlag(std::string_view arg) {
    const std::string lower = ToLowerAscii(arg);
    return lower == "--token" || lower == "-token" || lower == "/token" ||
           lower.rfind("--token=", 0) == 0 ||
           lower.rfind("-token=", 0) == 0 ||
           lower.rfind("/token=", 0) == 0;
}

DWORD FindParentProcessId(DWORD self_pid) noexcept {
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD parent_pid = 0;
    if (::Process32FirstW(snap, &entry)) {
        do {
            if (entry.th32ProcessID == self_pid) {
                parent_pid = entry.th32ParentProcessID;
                break;
            }
        } while (::Process32NextW(snap, &entry));
    }
    ::CloseHandle(snap);
    return parent_pid;
}

struct CliOptions {
    bool standalone = false;
    bool has_explicit_parent_pid = false;
    DWORD parent_pid = 0;
};

bool ParseCliArgs(int argc, char* argv[], CliOptions& out) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (IsForbiddenTokenFlag(arg)) {
            std::fprintf(stderr,
                         "[paneshift_engine] Refusing to start: auth token must be passed via stdin, never CLI args.\n");
            return false;
        }
        if (arg == "--standalone") {
            out.standalone = true;
            continue;
        }
        if (arg == "--parent-pid") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "[paneshift_engine] Missing value for --parent-pid.\n");
                return false;
            }
            const char* val = argv[++i];
            char* end_ptr = nullptr;
            const unsigned long parsed = std::strtoul(val, &end_ptr, 10);
            if (end_ptr == val || *end_ptr != '\0' || parsed == 0UL) {
                std::fprintf(stderr, "[paneshift_engine] Invalid --parent-pid value: %s\n", val);
                return false;
            }
            out.has_explicit_parent_pid = true;
            out.parent_pid = static_cast<DWORD>(parsed);
            continue;
        }
        std::fprintf(stderr, "[paneshift_engine] Unknown argument: %s\n", argv[i]);
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    CliOptions opts;
    if (!ParseCliArgs(argc, argv, opts)) {
        return 2;
    }

    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    paneshift::platform::windows::ScopedTimerResolution timer_res(1);

    std::string auth_token;
    std::string token_err;
    if (!paneshift::platform::windows::ReadAuthTokenFromStdin(auth_token, token_err)) {
        std::fprintf(stderr, "[paneshift_engine] Failed to read auth token from stdin: %s\n",
                     token_err.c_str());
        return 1;
    }

    HANDLE parent_handle = nullptr;
    if (!opts.standalone) {
        const DWORD self_pid = ::GetCurrentProcessId();
        const DWORD target_ppid =
            opts.has_explicit_parent_pid ? opts.parent_pid : FindParentProcessId(self_pid);
        if (target_ppid != 0 && target_ppid != self_pid) {
            parent_handle = ::OpenProcess(
                SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target_ppid);
            if (parent_handle == nullptr && opts.has_explicit_parent_pid) {
                std::fprintf(stderr,
                             "[paneshift_engine] Parent PID %lu is no longer alive; exiting.\n",
                             static_cast<unsigned long>(target_ppid));
                return 3;
            }
        } else if (opts.has_explicit_parent_pid) {
            std::fprintf(stderr, "[paneshift_engine] Invalid --parent-pid.\n");
            return 3;
        }
    }

    g_shutdown_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_shutdown_event == nullptr) {
        if (parent_handle != nullptr) {
            ::CloseHandle(parent_handle);
        }
        return 1;
    }
    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    auto clock = std::make_shared<paneshift::platform::windows::WinClock>();
    auto paths = std::make_shared<paneshift::platform::windows::WinDesktopPaths>();
    auto presenter = std::make_shared<paneshift::platform::windows::WinPresenter>();
    auto controller = std::make_shared<paneshift::core::EngineController>(clock, paths, presenter);

    paneshift::platform::windows::WinIpcServer ipc_server(
        *controller,
        clock,
        std::move(auth_token),
        [presenter]() { return presenter->CollectTelemetry(); },
        []() {
            if (g_shutdown_event != nullptr) {
                ::SetEvent(g_shutdown_event);
            }
        },
        true);

    if (!ipc_server.Start()) {
        std::fprintf(stderr, "[paneshift_engine] Failed to start WinIpcServer.\n");
        ::SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
        ::CloseHandle(g_shutdown_event);
        g_shutdown_event = nullptr;
        if (parent_handle != nullptr) {
            ::CloseHandle(parent_handle);
        }
        return 1;
    }

    HANDLE wait_handles[2] = {g_shutdown_event, parent_handle};
    const DWORD handle_count = (parent_handle != nullptr) ? 2U : 1U;
    const DWORD wait_res = ::WaitForMultipleObjects(handle_count, wait_handles, FALSE, INFINITE);

    if (wait_res == WAIT_OBJECT_0 + 1) {
        std::fprintf(stderr, "[paneshift_engine] Parent process exited; shutting down engine.\n");
    }

    paneshift::core::EngineCommand shutdown_cmd;
    shutdown_cmd.op = paneshift::core::CommandOp::Shutdown;
    (void)controller->HandleCommand(shutdown_cmd);

    ipc_server.Stop();
    presenter->DestroyAllWindows();
    presenter.reset();
    controller.reset();

    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, FALSE);
    ::CloseHandle(g_shutdown_event);
    g_shutdown_event = nullptr;
    if (parent_handle != nullptr) {
        ::CloseHandle(parent_handle);
    }

    return 0;
}
