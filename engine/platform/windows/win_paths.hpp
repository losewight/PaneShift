#pragma once

#include "paneshift/core/interfaces.hpp"

#include <filesystem>

namespace paneshift::platform::windows {

/// Windows desktop implementation of IPlatformPaths rooted at %LOCALAPPDATA%\PaneShift.
class WinDesktopPaths final : public core::IPlatformPaths {
public:
    explicit WinDesktopPaths(std::filesystem::path base_dir_override = {});

    [[nodiscard]] std::filesystem::path ConfigDir() const override;
    [[nodiscard]] std::filesystem::path CacheDir() const override;
    [[nodiscard]] std::filesystem::path LogDir() const override;

    [[nodiscard]] const std::filesystem::path& BaseDir() const noexcept { return base_dir_; }

private:
    std::filesystem::path base_dir_;
};

} // namespace paneshift::platform::windows
