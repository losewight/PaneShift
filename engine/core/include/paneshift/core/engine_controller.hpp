#pragma once

#include "paneshift/core/clock.hpp"
#include "paneshift/core/interfaces.hpp"
#include "paneshift/core/types.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace paneshift::core {

/// Unified engine control-plane interface shared by Windows IPC and Android JNI.
class IEngineController {
public:
    using EventCallback = std::function<void(const EngineEvent&)>;
    virtual ~IEngineController() = default;
    virtual void SetEventCallback(EventCallback cb) = 0;
    virtual CommandResult HandleCommand(const EngineCommand& cmd) = 0;
    virtual void AttachNativeSurface(uint32_t window_id, void* native_surface) = 0;
    virtual void DetachNativeSurface(uint32_t window_id) = 0;
};

/// Core state machine and command router for PaneShift engine instances.
class EngineController final : public IEngineController {
public:
    explicit EngineController(std::shared_ptr<IClock> clock = nullptr,
                              std::shared_ptr<IPlatformPaths> paths = nullptr,
                              std::shared_ptr<IWindowPresenter> presenter = nullptr);

    void SetEventCallback(EventCallback cb) override;
    CommandResult HandleCommand(const EngineCommand& cmd) override;
    void AttachNativeSurface(uint32_t window_id, void* native_surface) override;
    void DetachNativeSurface(uint32_t window_id) override;

    /// Called by platform presenter when user closes a local proxy window directly.
    void NotifyWindowClosedByUser(uint32_t window_id);

    /// Builds a thread-safe TelemetryTick event combining controller status and window stats.
    [[nodiscard]] EngineEvent BuildTelemetryEvent(
        std::vector<WindowTelemetryStats> window_stats = {}) const;

    [[nodiscard]] EngineState CurrentState() const;

private:
    struct TestWindowRecord {
        uint32_t window_id = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        std::string title;
        void* native_surface = nullptr;
    };

    CommandResult HandleGetStatus();
    CommandResult HandleOpenTestWindow(const EngineCommand& cmd,
                                       std::unique_lock<std::mutex>& lock,
                                       std::vector<EngineEvent>& pending_events);
    CommandResult HandleCloseTestWindow(const EngineCommand& cmd,
                                        std::unique_lock<std::mutex>& lock,
                                        std::vector<EngineEvent>& pending_events);
    CommandResult HandleShutdown(std::unique_lock<std::mutex>& lock,
                                 std::vector<EngineEvent>& pending_events);

    EngineStatusSnapshot BuildSnapshotLocked() const;
    void EmitEvents(const std::vector<EngineEvent>& events);

    std::shared_ptr<IClock> clock_;
    std::shared_ptr<IPlatformPaths> paths_;
    std::shared_ptr<IWindowPresenter> presenter_;
    uint64_t start_us_ = 0;

    mutable std::mutex mutex_;
    EngineState state_ = EngineState::Idle;
    uint32_t next_window_id_ = 1;
    std::map<uint32_t, TestWindowRecord> test_windows_;
    std::map<uint32_t, void*> attached_surfaces_;
    EventCallback event_cb_;
};

} // namespace paneshift::core
