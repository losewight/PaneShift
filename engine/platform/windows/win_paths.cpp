#include "win_paths.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <combaseapi.h>
#include <shlobj.h>

#include <memory>
#include <string>
#include <utility>

namespace paneshift::platform::windows {
namespace {

struct CoTaskMemDeleter {
    void operator()(wchar_t* ptr) const noexcept {
        if (ptr != nullptr) {
            ::CoTaskMemFree(ptr);
        }
    }
};

std::filesystem::path ResolveLocalAppDataBase() {
    PWSTR raw_path = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(
        FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &raw_path);
    std::unique_ptr<wchar_t, CoTaskMemDeleter> guard(raw_path);
    if (SUCCEEDED(hr) && raw_path != nullptr && raw_path[0] != L'\0') {
        return std::filesystem::path(raw_path) / L"PaneShift";
    }

    const DWORD needed = ::GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (needed > 1) {
        std::wstring buf(needed, L'\0');
        const DWORD copied = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf.data(), needed);
        if (copied > 0 && copied < needed) {
            buf.resize(copied);
            return std::filesystem::path(buf) / L"PaneShift";
        }
    }

    return std::filesystem::temp_directory_path() / L"PaneShift";
}

} // namespace

WinDesktopPaths::WinDesktopPaths(std::filesystem::path base_dir_override)
    : base_dir_(base_dir_override.empty() ? ResolveLocalAppDataBase()
                                          : std::move(base_dir_override)) {}

std::filesystem::path WinDesktopPaths::ConfigDir() const {
    return base_dir_ / "config";
}

std::filesystem::path WinDesktopPaths::CacheDir() const {
    return base_dir_ / "cache";
}

std::filesystem::path WinDesktopPaths::LogDir() const {
    return base_dir_ / "logs";
}

} // namespace paneshift::platform::windows
