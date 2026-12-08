#include "win_presenter.hpp"

#include "win_clock_mmcss.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <utility>

namespace paneshift::platform::windows {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kDispatcherClassName[] = L"PaneShiftDispatcherWindowClass";
constexpr wchar_t kFramelessWindowClassName[] = L"PaneShiftFramelessWindowClass";

constexpr UINT kMsgCreateWindow = WM_APP + 1;
constexpr UINT kMsgUpdateWindow = WM_APP + 2;
constexpr UINT kMsgDestroyWindow = WM_APP + 3;
constexpr UINT kMsgQuitUiThread = WM_APP + 4;

constexpr int kResizeBorderDip = 8;
constexpr int kDragCaptionHeightDip = 40;
constexpr int kCloseBtnWidthDip = 32;
constexpr int kCloseBtnHeightDip = 24;
constexpr int kCloseBtnMarginDip = 8;

struct CloseButtonRect {
    LONG left = 0;
    LONG top = 0;
    LONG right = 0;
    LONG bottom = 0;
};

int ScaleDip(int dip, UINT dpi) noexcept {
    return (dip * static_cast<int>(dpi) + 48) / 96;
}

CloseButtonRect ComputeCloseButtonRect(int client_w, int client_h, UINT dpi) noexcept {
    const LONG margin = static_cast<LONG>(ScaleDip(kCloseBtnMarginDip, dpi));
    const LONG btn_w = static_cast<LONG>(ScaleDip(kCloseBtnWidthDip, dpi));
    const LONG btn_h = static_cast<LONG>(ScaleDip(kCloseBtnHeightDip, dpi));
    CloseButtonRect r;
    r.right = std::max<LONG>(0L, static_cast<LONG>(client_w) - margin);
    r.left = std::max<LONG>(0L, r.right - btn_w);
    r.top = std::min<LONG>(margin, std::max<LONG>(0L, static_cast<LONG>(client_h) - btn_h));
    r.bottom = std::min<LONG>(static_cast<LONG>(client_h), r.top + btn_h);
    return r;
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return L"PaneShift Test Window";
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

UINT ComputeSyncIntervalForWindow(HWND hwnd) noexcept {
    HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (mon == nullptr) {
        return 1U;
    }
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(mon, &mi)) {
        return 1U;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!::EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        return 1U;
    }
    const DWORD hz = dm.dmDisplayFrequency;
    if (hz >= 115U && hz <= 125U) {
        return 2U; // 120Hz -> 60fps VSync
    }
    if (hz >= 175U && hz <= 185U) {
        return 3U; // 180Hz -> 60fps VSync
    }
    if (hz >= 235U && hz <= 245U) {
        return 4U; // 240Hz -> 60fps VSync
    }
    return 1U;
}

void HsvToRgb(float h_deg, float s, float v, float& r, float& g, float& b) noexcept {
    const float h = std::fmod(h_deg, 360.0F) / 60.0F;
    const int sector = static_cast<int>(std::floor(h));
    const float f = h - static_cast<float>(sector);
    const float p = v * (1.0F - s);
    const float q = v * (1.0F - s * f);
    const float t = v * (1.0F - s * (1.0F - f));
    switch (sector % 6) {
    case 0:
        r = v; g = t; b = p; break;
    case 1:
        r = q; g = v; b = p; break;
    case 2:
        r = p; g = v; b = t; break;
    case 3:
        r = p; g = q; b = v; break;
    case 4:
        r = t; g = p; b = v; break;
    default:
        r = v; g = p; b = q; break;
    }
}

} // namespace

struct WinPresenter::WindowEntry {
    WinPresenter* owner = nullptr;
    uint32_t window_id = 0;
    HWND hwnd = nullptr;
    core::PresenterCallbacks callbacks;

    std::atomic<uint32_t> width{1280U};
    std::atomic<uint32_t> height{720U};
    std::atomic<UINT> dpi{96U};
    std::atomic<bool> resize_pending{false};
    std::atomic<bool> minimized{false};
    std::atomic<bool> stop_render{false};
    std::atomic<bool> programmatic_destroy{false};
    std::atomic<bool> close_hover{false};

    std::thread render_thread;

    mutable std::mutex stats_mutex;
    std::array<double, 120> interval_samples_ms{};
    size_t sample_count = 0;
    size_t sample_cursor = 0;
    uint64_t frame_count = 0;
    double fps = 0.0;
    double avg_interval_ms = 0.0;
    double jitter_stddev_ms = 0.0;
    double max_interval_ms = 0.0;

    void RecordFrameIntervalUs(uint64_t dt_us) {
        const double dt_ms = static_cast<double>(dt_us) / 1000.0;
        std::lock_guard<std::mutex> lock(stats_mutex);
        ++frame_count;
        interval_samples_ms[sample_cursor] = dt_ms;
        sample_cursor = (sample_cursor + 1U) % interval_samples_ms.size();
        if (sample_count < interval_samples_ms.size()) {
            ++sample_count;
        }
        if (dt_ms > max_interval_ms) {
            max_interval_ms = dt_ms;
        }

        double sum = 0.0;
        for (size_t i = 0; i < sample_count; ++i) {
            sum += interval_samples_ms[i];
        }
        const double mean = sum / static_cast<double>(sample_count);
        double sq_diff_sum = 0.0;
        for (size_t i = 0; i < sample_count; ++i) {
            const double diff = interval_samples_ms[i] - mean;
            sq_diff_sum += diff * diff;
        }
        avg_interval_ms = mean;
        jitter_stddev_ms = std::sqrt(sq_diff_sum / static_cast<double>(sample_count));
        fps = mean > 0.0 ? (1000.0 / mean) : 0.0;
    }

    void IncrementFrameCountOnly() {
        std::lock_guard<std::mutex> lock(stats_mutex);
        ++frame_count;
    }

    [[nodiscard]] core::WindowTelemetryStats SnapshotStats() const {
        std::lock_guard<std::mutex> lock(stats_mutex);
        core::WindowTelemetryStats s;
        s.window_id = window_id;
        s.fps = fps;
        s.avg_interval_ms = avg_interval_ms;
        s.jitter_stddev_ms = jitter_stddev_ms;
        s.max_interval_ms = max_interval_ms;
        s.frame_count = frame_count;
        s.width = width.load(std::memory_order_relaxed);
        s.height = height.load(std::memory_order_relaxed);
        return s;
    }
};

namespace {

struct CreateWindowParams {
    std::shared_ptr<WinPresenter::WindowEntry> entry;
    std::wstring title;
    uint32_t width = 1280;
    uint32_t height = 720;
    HWND out_hwnd = nullptr;
};

struct UpdateWindowParams {
    HWND hwnd = nullptr;
    std::wstring title;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct UiThreadBootContext {
    WinPresenter* presenter = nullptr;
    std::mutex mutex;
    std::condition_variable cv;
    bool ready = false;
    bool ok = false;
    HWND dispatcher_hwnd = nullptr;
};

std::shared_ptr<WinPresenter::WindowEntry> LockEntry(HWND hwnd) noexcept {
    auto* weak_ptr = reinterpret_cast<std::weak_ptr<WinPresenter::WindowEntry>*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (weak_ptr == nullptr) {
        return nullptr;
    }
    return weak_ptr->lock();
}

LRESULT CALLBACK FramelessWindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        auto* weak_copy =
            static_cast<std::weak_ptr<WinPresenter::WindowEntry>*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(weak_copy));
        return TRUE;
    }
    case WM_NCDESTROY: {
        auto* weak_copy = reinterpret_cast<std::weak_ptr<WinPresenter::WindowEntry>*>(
            ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        delete weak_copy;
        return 0;
    }
    case WM_NCCALCSIZE: {
        if (wparam == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
            if (::IsZoomed(hwnd)) {
                HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (::GetMonitorInfoW(mon, &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
        mmi->ptMinTrackSize.x = 240;
        mmi->ptMinTrackSize.y = 160;
        return 0;
    }
    case WM_NCHITTEST: {
        RECT win_rect{};
        if (!::GetWindowRect(hwnd, &win_rect)) {
            return HTCLIENT;
        }
        const POINT screen_pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        UINT dpi = ::GetDpiForWindow(hwnd);
        if (dpi == 0U) {
            dpi = 96U;
        }
        const int border = ScaleDip(kResizeBorderDip, dpi);

        if (!::IsZoomed(hwnd)) {
            const bool on_left = screen_pt.x >= win_rect.left &&
                                 screen_pt.x < win_rect.left + border;
            const bool on_right = screen_pt.x <= win_rect.right &&
                                  screen_pt.x >= win_rect.right - border;
            const bool on_top = screen_pt.y >= win_rect.top &&
                                screen_pt.y < win_rect.top + border;
            const bool on_bottom = screen_pt.y <= win_rect.bottom &&
                                   screen_pt.y >= win_rect.bottom - border;

            if (on_top && on_left) return HTTOPLEFT;
            if (on_top && on_right) return HTTOPRIGHT;
            if (on_bottom && on_left) return HTBOTTOMLEFT;
            if (on_bottom && on_right) return HTBOTTOMRIGHT;
            if (on_left) return HTLEFT;
            if (on_right) return HTRIGHT;
            if (on_top) return HTTOP;
            if (on_bottom) return HTBOTTOM;
        }

        POINT client_pt = screen_pt;
        ::ScreenToClient(hwnd, &client_pt);
        RECT client_rect{};
        ::GetClientRect(hwnd, &client_rect);
        const CloseButtonRect close_rect = ComputeCloseButtonRect(
            client_rect.right - client_rect.left,
            client_rect.bottom - client_rect.top,
            dpi);

        if (client_pt.x >= close_rect.left && client_pt.x < close_rect.right &&
            client_pt.y >= close_rect.top && client_pt.y < close_rect.bottom) {
            if (auto entry = LockEntry(hwnd)) {
                entry->close_hover.store(true, std::memory_order_relaxed);
            }
            return HTCLIENT;
        }
        if (auto entry = LockEntry(hwnd)) {
            entry->close_hover.store(false, std::memory_order_relaxed);
        }

        if (client_pt.y < ScaleDip(kDragCaptionHeightDip, dpi)) {
            return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_LBUTTONUP: {
        const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        RECT client_rect{};
        ::GetClientRect(hwnd, &client_rect);
        UINT dpi = ::GetDpiForWindow(hwnd);
        if (dpi == 0U) {
            dpi = 96U;
        }
        const CloseButtonRect close_rect = ComputeCloseButtonRect(
            client_rect.right - client_rect.left,
            client_rect.bottom - client_rect.top,
            dpi);
        if (pt.x >= close_rect.left && pt.x < close_rect.right &&
            pt.y >= close_rect.top && pt.y < close_rect.bottom) {
            ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    }
    case WM_SIZE: {
        if (auto entry = LockEntry(hwnd)) {
            if (wparam == SIZE_MINIMIZED) {
                entry->minimized.store(true, std::memory_order_release);
            } else {
                entry->minimized.store(false, std::memory_order_release);
                const uint32_t new_w = std::max<uint32_t>(1U, LOWORD(lparam));
                const uint32_t new_h = std::max<uint32_t>(1U, HIWORD(lparam));
                entry->width.store(new_w, std::memory_order_release);
                entry->height.store(new_h, std::memory_order_release);
                entry->resize_pending.store(true, std::memory_order_release);
            }
        }
        return 0;
    }
    case WM_DPICHANGED: {
        const UINT new_dpi = HIWORD(wparam);
        if (auto entry = LockEntry(hwnd)) {
            entry->dpi.store(new_dpi, std::memory_order_release);
        }
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        if (suggested != nullptr) {
            ::SetWindowPos(hwnd,
                           nullptr,
                           suggested->left,
                           suggested->top,
                           suggested->right - suggested->left,
                           suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_CLOSE: {
        if (auto entry = LockEntry(hwnd)) {
            if (!entry->programmatic_destroy.load(std::memory_order_acquire) &&
                entry->owner != nullptr) {
                entry->owner->NotifyHwndUserClosed(entry->window_id);
                return 0;
            }
        }
        ::DestroyWindow(hwnd);
        return 0;
    }
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK DispatcherWindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case kMsgCreateWindow: {
        auto* params = reinterpret_cast<CreateWindowParams*>(lparam);
        if (params == nullptr || !params->entry) {
            return 0;
        }
        auto* weak_heap = new std::weak_ptr<WinPresenter::WindowEntry>(params->entry);
        const int cascade = static_cast<int>((params->entry->window_id - 1U) % 8U) * 32;
        const int x = 120 + cascade;
        const int y = 100 + cascade;
        const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
        const DWORD ex_style = WS_EX_APPWINDOW;

        HWND created = ::CreateWindowExW(
            ex_style,
            kFramelessWindowClassName,
            params->title.c_str(),
            style,
            x,
            y,
            static_cast<int>(params->width),
            static_cast<int>(params->height),
            nullptr,
            nullptr,
            ::GetModuleHandleW(nullptr),
            weak_heap);

        if (created == nullptr) {
            delete weak_heap;
            return 0;
        }

        // Enable dark window border accent if supported (Windows 11 / 10 20H1+).
        const BOOL dark = TRUE;
        constexpr DWORD kDwmUseImmersiveDarkMode = 20;
        ::DwmSetWindowAttribute(created, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));

        params->entry->dpi.store(::GetDpiForWindow(created), std::memory_order_release);
        ::SetWindowPos(created,
                       nullptr,
                       x,
                       y,
                       static_cast<int>(params->width),
                       static_cast<int>(params->height),
                       SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW);

        params->out_hwnd = created;
        return 1;
    }
    case kMsgUpdateWindow: {
        auto* params = reinterpret_cast<UpdateWindowParams*>(lparam);
        if (params != nullptr && params->hwnd != nullptr && ::IsWindow(params->hwnd)) {
            if (!params->title.empty()) {
                ::SetWindowTextW(params->hwnd, params->title.c_str());
            }
            if (params->width > 0 && params->height > 0) {
                ::SetWindowPos(params->hwnd,
                               nullptr,
                               0,
                               0,
                               static_cast<int>(params->width),
                               static_cast<int>(params->height),
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        return 1;
    }
    case kMsgDestroyWindow: {
        HWND target = reinterpret_cast<HWND>(lparam);
        if (target != nullptr && ::IsWindow(target)) {
            ::DestroyWindow(target);
        }
        return 1;
    }
    case kMsgQuitUiThread: {
        ::DestroyWindow(hwnd);
        ::PostQuitMessage(0);
        return 0;
    }
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

WinPresenter::~WinPresenter() {
    DestroyAllWindows();
    StopUiThread();
}

bool WinPresenter::EnsureUiThreadStarted() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (ui_started_) {
        return !ui_failed_ && dispatcher_hwnd_ != nullptr;
    }

    auto boot = std::make_shared<UiThreadBootContext>();
    boot->presenter = this;

    ui_started_ = true;
    ui_thread_ = std::thread([this, boot]() {
        MSG msg{};
        ::PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

        const HINSTANCE hinst = ::GetModuleHandleW(nullptr);

        WNDCLASSEXW disp_cls{};
        disp_cls.cbSize = sizeof(disp_cls);
        disp_cls.lpfnWndProc = DispatcherWindowProc;
        disp_cls.hInstance = hinst;
        disp_cls.lpszClassName = kDispatcherClassName;
        ::RegisterClassExW(&disp_cls);

        WNDCLASSEXW win_cls{};
        win_cls.cbSize = sizeof(win_cls);
        win_cls.style = CS_DBLCLKS;
        win_cls.lpfnWndProc = FramelessWindowProc;
        win_cls.hInstance = hinst;
        win_cls.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        win_cls.hbrBackground = nullptr;
        win_cls.lpszClassName = kFramelessWindowClassName;
        ::RegisterClassExW(&win_cls);

        HWND dispatcher = ::CreateWindowExW(
            0,
            kDispatcherClassName,
            L"PaneShiftDispatcher",
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            nullptr,
            hinst,
            nullptr);

        {
            std::lock_guard<std::mutex> boot_lock(boot->mutex);
            boot->dispatcher_hwnd = dispatcher;
            boot->ok = (dispatcher != nullptr);
            boot->ready = true;
        }
        boot->cv.notify_all();

        if (dispatcher == nullptr) {
            return;
        }

        while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    });

    std::unique_lock<std::mutex> boot_lock(boot->mutex);
    boot->cv.wait(boot_lock, [&]() { return boot->ready; });
    dispatcher_hwnd_ = boot->dispatcher_hwnd;
    ui_failed_ = !boot->ok;
    return boot->ok;
}

void WinPresenter::StopUiThread() {
    HWND dispatcher = nullptr;
    std::thread thread_to_join;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!ui_started_) {
            return;
        }
        dispatcher = static_cast<HWND>(dispatcher_hwnd_);
        dispatcher_hwnd_ = nullptr;
        thread_to_join = std::move(ui_thread_);
        ui_started_ = false;
    }

    if (dispatcher != nullptr && ::IsWindow(dispatcher)) {
        ::PostMessageW(dispatcher, kMsgQuitUiThread, 0, 0);
    }
    if (thread_to_join.joinable()) {
        thread_to_join.join();
    }
}

bool WinPresenter::CreateOrUpdateWindow(const core::WindowNode& info,
                                        core::PresenterCallbacks callbacks) {
    if (info.window_id == 0) {
        return false;
    }
    if (!EnsureUiThreadStarted()) {
        return false;
    }

    const uint32_t target_w = std::max<uint32_t>(1U, static_cast<uint32_t>(std::lround(info.logical_w)));
    const uint32_t target_h = std::max<uint32_t>(1U, static_cast<uint32_t>(std::lround(info.logical_h)));
    const std::wstring wide_title = Utf8ToWide(info.title.empty() ? "PaneShift Test Window" : info.title);

    HWND existing_hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        if (const auto it = windows_.find(info.window_id); it != windows_.end()) {
            it->second->callbacks = std::move(callbacks);
            existing_hwnd = it->second->hwnd;
        }
    }
    if (existing_hwnd != nullptr) {
        UpdateWindowParams upd{existing_hwnd, wide_title, target_w, target_h};
        ::SendMessageW(static_cast<HWND>(dispatcher_hwnd_),
                       kMsgUpdateWindow,
                       0,
                       reinterpret_cast<LPARAM>(&upd));
        return true;
    }

    auto entry = std::make_shared<WindowEntry>();
    entry->owner = this;
    entry->window_id = info.window_id;
    entry->callbacks = std::move(callbacks);
    entry->width.store(target_w, std::memory_order_release);
    entry->height.store(target_h, std::memory_order_release);

    CreateWindowParams create_params;
    create_params.entry = entry;
    create_params.title = wide_title;
    create_params.width = target_w;
    create_params.height = target_h;

    const LRESULT created_ok = ::SendMessageW(static_cast<HWND>(dispatcher_hwnd_),
                                            kMsgCreateWindow,
                                            0,
                                            reinterpret_cast<LPARAM>(&create_params));
    if (created_ok == 0 || create_params.out_hwnd == nullptr) {
        return false;
    }
    entry->hwnd = create_params.out_hwnd;

    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        windows_.emplace(info.window_id, entry);
    }

    entry->render_thread = std::thread(&WinPresenter::RenderThreadMain, this, entry);
    return true;
}

void WinPresenter::PresentVideoFrame(uint32_t window_id,
                                     const core::DecodedFrameView& frame) {
    (void)window_id;
    (void)frame;
}

void WinPresenter::PresentAlphaImage(uint32_t window_id,
                                     const core::AlphaImageFrame& image) {
    (void)window_id;
    (void)image;
}

void WinPresenter::UpdateCursor(const core::CursorShape& cursor) {
    (void)cursor;
}

void WinPresenter::DestroyWindow(uint32_t window_id) {
    std::shared_ptr<WindowEntry> entry;
    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        const auto it = windows_.find(window_id);
        if (it == windows_.end()) {
            return;
        }
        entry = std::move(it->second);
        windows_.erase(it);
    }

    entry->programmatic_destroy.store(true, std::memory_order_release);
    entry->stop_render.store(true, std::memory_order_release);
    if (entry->render_thread.joinable()) {
        entry->render_thread.join();
    }

    HWND dispatcher = nullptr;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        dispatcher = static_cast<HWND>(dispatcher_hwnd_);
    }
    if (dispatcher != nullptr && entry->hwnd != nullptr && ::IsWindow(entry->hwnd)) {
        ::SendMessageW(dispatcher,
                       kMsgDestroyWindow,
                       0,
                       reinterpret_cast<LPARAM>(entry->hwnd));
    }
}

void WinPresenter::DestroyAllWindows() {
    std::vector<std::shared_ptr<WindowEntry>> to_destroy;
    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        to_destroy.reserve(windows_.size());
        for (auto& [id, entry] : windows_) {
            (void)id;
            to_destroy.push_back(std::move(entry));
        }
        windows_.clear();
    }

    HWND dispatcher = nullptr;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        dispatcher = static_cast<HWND>(dispatcher_hwnd_);
    }

    for (auto& entry : to_destroy) {
        entry->programmatic_destroy.store(true, std::memory_order_release);
        entry->stop_render.store(true, std::memory_order_release);
        if (entry->render_thread.joinable()) {
            entry->render_thread.join();
        }
        if (dispatcher != nullptr && entry->hwnd != nullptr && ::IsWindow(entry->hwnd)) {
            ::SendMessageW(dispatcher,
                           kMsgDestroyWindow,
                           0,
                           reinterpret_cast<LPARAM>(entry->hwnd));
        }
    }
}

void WinPresenter::NotifyHwndUserClosed(uint32_t window_id) {
    std::shared_ptr<WindowEntry> entry;
    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        const auto it = windows_.find(window_id);
        if (it == windows_.end()) {
            return;
        }
        entry = std::move(it->second);
        windows_.erase(it);
    }

    entry->stop_render.store(true, std::memory_order_release);
    if (entry->render_thread.joinable()) {
        entry->render_thread.join();
    }
    if (entry->hwnd != nullptr && ::IsWindow(entry->hwnd)) {
        ::DestroyWindow(entry->hwnd);
    }
    if (entry->callbacks.on_window_closed_by_user) {
        entry->callbacks.on_window_closed_by_user(window_id);
    }
}

std::vector<core::WindowTelemetryStats> WinPresenter::CollectTelemetry() const {
    std::vector<std::shared_ptr<WindowEntry>> snapshot_entries;
    {
        std::lock_guard<std::mutex> lock(windows_mutex_);
        snapshot_entries.reserve(windows_.size());
        for (const auto& [id, entry] : windows_) {
            (void)id;
            snapshot_entries.push_back(entry);
        }
    }

    std::vector<core::WindowTelemetryStats> out;
    out.reserve(snapshot_entries.size());
    for (const auto& entry : snapshot_entries) {
        out.push_back(entry->SnapshotStats());
    }
    return out;
}

size_t WinPresenter::ActiveWindowCount() const {
    std::lock_guard<std::mutex> lock(windows_mutex_);
    return windows_.size();
}

void WinPresenter::RenderThreadMain(std::shared_ptr<WindowEntry> entry) {
    ScopedMmcssThread mmcss(L"Games");

    struct D3DResources {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> ctx;
        ComPtr<ID3D11DeviceContext1> ctx1;
        ComPtr<IDXGISwapChain1> swap_chain;
        ComPtr<IDXGISwapChain2> swap_chain2;
        ComPtr<ID3D11RenderTargetView> rtv;
        HANDLE waitable = nullptr;

        void Reset() {
            rtv.Reset();
            if (ctx) {
                ctx->ClearState();
                ctx->Flush();
            }
            if (waitable != nullptr) {
                ::CloseHandle(waitable);
                waitable = nullptr;
            }
            swap_chain2.Reset();
            swap_chain.Reset();
            ctx1.Reset();
            ctx.Reset();
            device.Reset();
        }
        ~D3DResources() { Reset(); }
    };

    auto build_rtv = [](D3DResources& res) -> bool {
        res.rtv.Reset();
        ComPtr<ID3D11Texture2D> back_buffer;
        HRESULT hr = res.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(hr) || !back_buffer) {
            return false;
        }
        hr = res.device->CreateRenderTargetView(back_buffer.Get(), nullptr, &res.rtv);
        return SUCCEEDED(hr) && res.rtv;
    };

    auto init_d3d = [&](D3DResources& res) -> bool {
        res.Reset();
        const D3D_FEATURE_LEVEL feature_levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

        HRESULT hr = ::D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            feature_levels,
            static_cast<UINT>(std::size(feature_levels)),
            D3D11_SDK_VERSION,
            &res.device,
            nullptr,
            &res.ctx);

        if (FAILED(hr)) {
            hr = ::D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                flags,
                feature_levels,
                static_cast<UINT>(std::size(feature_levels)),
                D3D11_SDK_VERSION,
                &res.device,
                nullptr,
                &res.ctx);
        }
        if (FAILED(hr) || !res.device || !res.ctx) {
            std::fprintf(stderr, "[WinPresenter] D3D11CreateDevice failed: 0x%08lx\n",
                         static_cast<unsigned long>(hr));
            return false;
        }

        res.ctx.As(&res.ctx1);

        ComPtr<IDXGIDevice> dxgi_device;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(res.device.As(&dxgi_device)) ||
            FAILED(dxgi_device->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
            std::fprintf(stderr, "[WinPresenter] Failed to query IDXGIFactory2.\n");
            return false;
        }

        factory->MakeWindowAssociation(entry->hwnd, DXGI_MWA_NO_ALT_ENTER);

        const uint32_t w = std::max<uint32_t>(1U, entry->width.load(std::memory_order_acquire));
        const uint32_t h = std::max<uint32_t>(1U, entry->height.load(std::memory_order_acquire));

        DXGI_SWAP_CHAIN_DESC1 sc_desc{};
        sc_desc.Width = w;
        sc_desc.Height = h;
        sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sc_desc.SampleDesc.Count = 1;
        sc_desc.SampleDesc.Quality = 0;
        sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc_desc.BufferCount = 2;
        sc_desc.Scaling = DXGI_SCALING_STRETCH;
        sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sc_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        hr = factory->CreateSwapChainForHwnd(
            res.device.Get(), entry->hwnd, &sc_desc, nullptr, nullptr, &res.swap_chain);
        if (FAILED(hr) || !res.swap_chain) {
            std::fprintf(stderr, "[WinPresenter] CreateSwapChainForHwnd failed: 0x%08lx\n",
                         static_cast<unsigned long>(hr));
            return false;
        }

        hr = res.swap_chain.As(&res.swap_chain2);
        if (FAILED(hr) || !res.swap_chain2) {
            std::fprintf(stderr, "[WinPresenter] IDXGISwapChain2 unavailable: 0x%08lx\n",
                         static_cast<unsigned long>(hr));
            return false;
        }

        res.swap_chain2->SetMaximumFrameLatency(1U);
        res.waitable = res.swap_chain2->GetFrameLatencyWaitableObject();
        if (res.waitable == nullptr) {
            std::fprintf(stderr, "[WinPresenter] GetFrameLatencyWaitableObject returned null.\n");
            return false;
        }

        return build_rtv(res);
    };

    D3DResources res;
    if (!init_d3d(res)) {
        return;
    }

    const uint64_t start_us = QpcNowUs();
    uint64_t last_present_us = 0;
    UINT sync_interval = ComputeSyncIntervalForWindow(entry->hwnd);
    uint64_t last_refresh_check_us = start_us;

    while (!entry->stop_render.load(std::memory_order_acquire)) {
        const DWORD wait_res = ::WaitForSingleObjectEx(res.waitable, 100, FALSE);
        if (entry->stop_render.load(std::memory_order_acquire)) {
            break;
        }
        if (wait_res == WAIT_FAILED) {
            ::Sleep(8);
            continue;
        }

        if (entry->minimized.load(std::memory_order_acquire)) {
            last_present_us = 0;
            ::Sleep(16);
            continue;
        }

        if (entry->resize_pending.exchange(false, std::memory_order_acq_rel)) {
            const uint32_t new_w = std::max<uint32_t>(1U, entry->width.load(std::memory_order_acquire));
            const uint32_t new_h = std::max<uint32_t>(1U, entry->height.load(std::memory_order_acquire));
            res.rtv.Reset();
            res.ctx->OMSetRenderTargets(0, nullptr, nullptr);
            res.ctx->Flush();
            const HRESULT rhr = res.swap_chain->ResizeBuffers(
                0,
                new_w,
                new_h,
                DXGI_FORMAT_UNKNOWN,
                DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
            if (rhr == DXGI_ERROR_DEVICE_REMOVED || rhr == DXGI_ERROR_DEVICE_RESET) {
                if (!init_d3d(res)) {
                    break;
                }
                last_present_us = 0;
                continue;
            }
            if (FAILED(rhr) || !build_rtv(res)) {
                last_present_us = 0;
                ::Sleep(16);
                continue;
            }
            sync_interval = ComputeSyncIntervalForWindow(entry->hwnd);
            last_present_us = 0;
        }

        const uint64_t now_draw_us = QpcNowUs();
        if (now_draw_us - last_refresh_check_us >= 2'000'000ULL) {
            last_refresh_check_us = now_draw_us;
            sync_interval = ComputeSyncIntervalForWindow(entry->hwnd);
        }

        const double elapsed_sec = static_cast<double>(now_draw_us - start_us) / 1'000'000.0;
        float bg_r = 0.08F;
        float bg_g = 0.14F;
        float bg_b = 0.22F;
        HsvToRgb(static_cast<float>(std::fmod(elapsed_sec * 24.0, 360.0)),
                 0.45F,
                 0.26F,
                 bg_r,
                 bg_g,
                 bg_b);
        const float clear_color[4] = {bg_r, bg_g, bg_b, 1.0F};
        res.ctx->ClearRenderTargetView(res.rtv.Get(), clear_color);

        const int cur_w = static_cast<int>(entry->width.load(std::memory_order_relaxed));
        const int cur_h = static_cast<int>(entry->height.load(std::memory_order_relaxed));

        if (res.ctx1 && cur_w > 16 && cur_h > 48) {
            // Top frameless drag-bar strip
            const UINT dpi = entry->dpi.load(std::memory_order_relaxed);
            const int header_h = std::min(cur_h, ScaleDip(kDragCaptionHeightDip, dpi));
            const D3D11_RECT header_rect{0, 0, cur_w, header_h};
            const float header_color[4] = {0.10F, 0.12F, 0.16F, 1.0F};
            res.ctx1->ClearView(res.rtv.Get(), header_color, &header_rect, 1);

            // Top-right [X] close button indicator
            const CloseButtonRect cb = ComputeCloseButtonRect(cur_w, cur_h, dpi);
            if (cb.right > cb.left && cb.bottom > cb.top) {
                const D3D11_RECT close_rect{cb.left, cb.top, cb.right, cb.bottom};
                const bool hovered = entry->close_hover.load(std::memory_order_relaxed);
                const std::array<float, 4> close_color = hovered
                    ? std::array<float, 4>{0.88F, 0.24F, 0.24F, 1.0F}
                    : std::array<float, 4>{0.62F, 0.20F, 0.22F, 1.0F};
                res.ctx1->ClearView(res.rtv.Get(), close_color.data(), &close_rect, 1);
            }

            // Smooth 60fps sweeping vertical motion bar for visual jitter inspection
            const double phase = 0.5 + 0.5 * std::sin(elapsed_sec * 2.2);
            const int bar_w = std::max(8, cur_w / 24);
            const int max_x = std::max(1, cur_w - bar_w);
            const int bar_x = static_cast<int>(phase * static_cast<double>(max_x));
            const D3D11_RECT bar_rect{bar_x, header_h + 8, bar_x + bar_w, cur_h - 8};
            if (bar_rect.right > bar_rect.left && bar_rect.bottom > bar_rect.top) {
                const float bar_color[4] = {0.92F, 0.96F, 1.0F, 1.0F};
                res.ctx1->ClearView(res.rtv.Get(), bar_color, &bar_rect, 1);
            }
        }

        const HRESULT phr = res.swap_chain->Present(sync_interval, 0);
        if (phr == DXGI_STATUS_OCCLUDED) {
            last_present_us = 0;
            ::Sleep(16);
            continue;
        }
        if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
            if (!init_d3d(res)) {
                break;
            }
            last_present_us = 0;
            continue;
        }
        if (FAILED(phr)) {
            last_present_us = 0;
            ::Sleep(16);
            continue;
        }

        const uint64_t presented_us = QpcNowUs();
        if (last_present_us > 0 && presented_us > last_present_us) {
            entry->RecordFrameIntervalUs(presented_us - last_present_us);
        } else {
            entry->IncrementFrameCountOnly();
        }
        last_present_us = presented_us;
    }
}

} // namespace paneshift::platform::windows
