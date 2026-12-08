#pragma once

#include "paneshift/core/interfaces.hpp"
#include "paneshift/core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace paneshift::platform::windows {

/// Native Windows presenter backed by a dedicated Win32 message-pump thread
/// and per-window MMCSS-boosted D3D11 + DXGI FLIP_DISCARD waitable swapchains.
///
/// Phase 0 renders an animated 60fps test pattern with QPC frame-interval jitter
/// statistics; Phase 1+ extends PresentVideoFrame / PresentAlphaImage.
class WinPresenter final : public core::IWindowPresenter {
public:
    struct WindowEntry;

    WinPresenter() = default;
    ~WinPresenter() override;

    WinPresenter(const WinPresenter&) = delete;
    WinPresenter& operator=(const WinPresenter&) = delete;
    WinPresenter(WinPresenter&&) = delete;
    WinPresenter& operator=(WinPresenter&&) = delete;

    bool CreateOrUpdateWindow(const core::WindowNode& info,
                              core::PresenterCallbacks callbacks) override;
    void PresentVideoFrame(uint32_t window_id,
                           const core::DecodedFrameView& frame) override;
    void PresentAlphaImage(uint32_t window_id,
                           const core::AlphaImageFrame& image) override;
    void UpdateCursor(const core::CursorShape& cursor) override;
    void DestroyWindow(uint32_t window_id) override;

    void DestroyAllWindows();

    [[nodiscard]] std::vector<core::WindowTelemetryStats> CollectTelemetry() const;
    [[nodiscard]] size_t ActiveWindowCount() const;

    /// Internal callback used by Win32 window procedure on user-initiated close.
    void NotifyHwndUserClosed(uint32_t window_id);

private:
    bool EnsureUiThreadStarted();
    void StopUiThread();
    void UiThreadMain();
    void RenderThreadMain(std::shared_ptr<WindowEntry> entry);

    mutable std::mutex lifecycle_mutex_;
    bool ui_started_ = false;
    bool ui_failed_ = false;
    void* dispatcher_hwnd_ = nullptr;
    std::thread ui_thread_;

    mutable std::mutex windows_mutex_;
    std::map<uint32_t, std::shared_ptr<WindowEntry>> windows_;
};

} // namespace paneshift::platform::windows
