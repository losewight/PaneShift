#include "paneshift/core/engine_controller.hpp"

#include <utility>

namespace paneshift::core {

EngineController::EngineController(std::shared_ptr<IClock> clock,
                                   std::shared_ptr<IPlatformPaths> paths,
                                   std::shared_ptr<IWindowPresenter> presenter)
    : clock_(clock ? std::move(clock) : std::make_shared<SteadyClock>()),
      paths_(std::move(paths)),
      presenter_(std::move(presenter)),
      start_us_(clock_->NowUs()) {}

void EngineController::SetEventCallback(EventCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    event_cb_ = std::move(cb);
}

CommandResult EngineController::HandleCommand(const EngineCommand& cmd) {
    CommandResult result;
    std::vector<EngineEvent> pending_events;

    {
        std::unique_lock<std::mutex> lock(mutex_);
        switch (cmd.op) {
        case CommandOp::GetStatus:
            result = HandleGetStatus();
            break;
        case CommandOp::OpenTestWindow:
            result = HandleOpenTestWindow(cmd, lock, pending_events);
            break;
        case CommandOp::CloseTestWindow:
            result = HandleCloseTestWindow(cmd, lock, pending_events);
            break;
        case CommandOp::Shutdown:
            result = HandleShutdown(lock, pending_events);
            break;
        default:
            result.ok = false;
            result.error = ErrorCode::InvalidArgument;
            result.message = "Unknown command op";
            result.status = BuildSnapshotLocked();
            break;
        }
    }

    EmitEvents(pending_events);
    return result;
}

void EngineController::AttachNativeSurface(uint32_t window_id, void* native_surface) {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_surfaces_[window_id] = native_surface;
    if (const auto it = test_windows_.find(window_id); it != test_windows_.end()) {
        it->second.native_surface = native_surface;
    }
}

void EngineController::DetachNativeSurface(uint32_t window_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_surfaces_.erase(window_id);
    if (const auto it = test_windows_.find(window_id); it != test_windows_.end()) {
        it->second.native_surface = nullptr;
    }
}

void EngineController::NotifyWindowClosedByUser(uint32_t window_id) {
    std::vector<EngineEvent> pending_events;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto erased = test_windows_.erase(window_id);
        attached_surfaces_.erase(window_id);
        if (erased == 0) {
            return;
        }

        const uint64_t now_us = clock_->NowUs();
        pending_events.push_back(EngineEvent{
            .type = EngineEventType::WindowClosedByUser,
            .state = state_,
            .window_id = window_id,
            .timestamp_us = now_us,
            .error = ErrorCode::Ok,
            .detail = "Test window closed by user",
        });

        if (test_windows_.empty() && state_ == EngineState::ClientConnected) {
            state_ = EngineState::Idle;
            pending_events.push_back(EngineEvent{
                .type = EngineEventType::StateChanged,
                .state = state_,
                .window_id = 0,
                .timestamp_us = now_us,
                .error = ErrorCode::Ok,
                .detail = "All test windows closed; returned to Idle",
            });
        }
    }
    EmitEvents(pending_events);
}

EngineEvent EngineController::BuildTelemetryEvent(
    std::vector<WindowTelemetryStats> window_stats) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EngineEvent ev;
    ev.type = EngineEventType::TelemetryTick;
    ev.state = state_;
    ev.window_id = 0;
    ev.timestamp_us = clock_->NowUs();
    ev.error = ErrorCode::Ok;
    ev.detail = "telemetry";
    ev.status = BuildSnapshotLocked();
    ev.window_telemetry = std::move(window_stats);
    return ev;
}

EngineState EngineController::CurrentState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

CommandResult EngineController::HandleGetStatus() {
    CommandResult res;
    res.ok = true;
    res.error = ErrorCode::Ok;
    res.message = "ok";
    res.status = BuildSnapshotLocked();
    return res;
}

CommandResult EngineController::HandleOpenTestWindow(
    const EngineCommand& cmd,
    std::unique_lock<std::mutex>& lock,
    std::vector<EngineEvent>& pending_events) {
    CommandResult res;
    if (state_ == EngineState::ShuttingDown) {
        res.ok = false;
        res.error = ErrorCode::InvalidState;
        res.message = "Engine is shutting down";
        res.status = BuildSnapshotLocked();
        return res;
    }
    if (cmd.width == 0 || cmd.height == 0) {
        res.ok = false;
        res.error = ErrorCode::InvalidArgument;
        res.message = "Test window dimensions must be positive";
        res.status = BuildSnapshotLocked();
        return res;
    }

    uint32_t assigned_id = cmd.window_id;
    if (assigned_id == 0) {
        while (test_windows_.contains(next_window_id_) || next_window_id_ == 0) {
            ++next_window_id_;
        }
        assigned_id = next_window_id_++;
    } else if (test_windows_.contains(assigned_id)) {
        res.ok = false;
        res.error = ErrorCode::AlreadyExists;
        res.message = "Window ID already exists";
        res.status = BuildSnapshotLocked();
        return res;
    }

    TestWindowRecord record;
    record.window_id = assigned_id;
    record.width = cmd.width;
    record.height = cmd.height;
    record.title = cmd.title.empty() ? "PaneShift Test Window" : cmd.title;
    if (const auto surf_it = attached_surfaces_.find(assigned_id);
        surf_it != attached_surfaces_.end()) {
        record.native_surface = surf_it->second;
    }

    WindowNode node;
    node.window_id = assigned_id;
    node.parent_window_id = 0;
    node.app_id = "paneshift.test";
    node.kind = WindowKind::Main;
    node.encoding_kind = EncodingKind::VideoH264;
    node.focusable = true;
    node.has_alpha = false;
    node.logical_w = static_cast<float>(cmd.width);
    node.logical_h = static_cast<float>(cmd.height);
    node.title = record.title;

    test_windows_.emplace(assigned_id, std::move(record));
    const auto presenter = presenter_;

    if (presenter) {
        PresenterCallbacks callbacks;
        callbacks.on_window_closed_by_user = [this](uint32_t wid) {
            NotifyWindowClosedByUser(wid);
        };

        lock.unlock();
        const bool created = presenter->CreateOrUpdateWindow(node, std::move(callbacks));
        lock.lock();

        if (!created) {
            test_windows_.erase(assigned_id);
            attached_surfaces_.erase(assigned_id);
            res.ok = false;
            res.error = ErrorCode::InternalError;
            res.message = "Failed to create native test window";
            res.status = BuildSnapshotLocked();
            return res;
        }

        if (state_ == EngineState::ShuttingDown || !test_windows_.contains(assigned_id)) {
            lock.unlock();
            presenter->DestroyWindow(assigned_id);
            lock.lock();
            res.ok = false;
            res.error = ErrorCode::InvalidState;
            res.message = "Test window closed concurrently during creation";
            res.status = BuildSnapshotLocked();
            return res;
        }
    }

    const uint64_t now_us = clock_->NowUs();
    if (state_ == EngineState::Idle) {
        state_ = EngineState::ClientConnected;
        pending_events.push_back(EngineEvent{
            .type = EngineEventType::StateChanged,
            .state = state_,
            .window_id = assigned_id,
            .timestamp_us = now_us,
            .error = ErrorCode::Ok,
            .detail = "Entered ClientConnected for test window",
        });
    }

    pending_events.push_back(EngineEvent{
        .type = EngineEventType::TestWindowOpened,
        .state = state_,
        .window_id = assigned_id,
        .timestamp_us = now_us,
        .error = ErrorCode::Ok,
        .detail = "Test window opened",
    });

    res.ok = true;
    res.error = ErrorCode::Ok;
    res.message = "ok";
    res.window_id = assigned_id;
    res.status = BuildSnapshotLocked();
    return res;
}

CommandResult EngineController::HandleCloseTestWindow(
    const EngineCommand& cmd,
    std::unique_lock<std::mutex>& lock,
    std::vector<EngineEvent>& pending_events) {
    CommandResult res;
    if (state_ == EngineState::ShuttingDown) {
        res.ok = false;
        res.error = ErrorCode::InvalidState;
        res.message = "Engine is shutting down";
        res.status = BuildSnapshotLocked();
        return res;
    }
    if (cmd.window_id == 0) {
        res.ok = false;
        res.error = ErrorCode::InvalidArgument;
        res.message = "window_id must be non-zero";
        res.status = BuildSnapshotLocked();
        return res;
    }

    const auto it = test_windows_.find(cmd.window_id);
    if (it == test_windows_.end()) {
        res.ok = false;
        res.error = ErrorCode::NotFound;
        res.message = "Test window not found";
        res.status = BuildSnapshotLocked();
        return res;
    }

    test_windows_.erase(it);
    attached_surfaces_.erase(cmd.window_id);
    const auto presenter = presenter_;

    const uint64_t now_us = clock_->NowUs();
    pending_events.push_back(EngineEvent{
        .type = EngineEventType::TestWindowClosed,
        .state = state_,
        .window_id = cmd.window_id,
        .timestamp_us = now_us,
        .error = ErrorCode::Ok,
        .detail = "Test window closed",
    });

    if (test_windows_.empty() && state_ == EngineState::ClientConnected) {
        state_ = EngineState::Idle;
        pending_events.push_back(EngineEvent{
            .type = EngineEventType::StateChanged,
            .state = state_,
            .window_id = 0,
            .timestamp_us = now_us,
            .error = ErrorCode::Ok,
            .detail = "All test windows closed; returned to Idle",
        });
    }

    res.ok = true;
    res.error = ErrorCode::Ok;
    res.message = "ok";
    res.window_id = cmd.window_id;
    res.status = BuildSnapshotLocked();

    if (presenter) {
        lock.unlock();
        presenter->DestroyWindow(cmd.window_id);
        lock.lock();
    }

    return res;
}

CommandResult EngineController::HandleShutdown(std::unique_lock<std::mutex>& lock,
                                                  std::vector<EngineEvent>& pending_events) {
    CommandResult res;
    const uint64_t now_us = clock_->NowUs();
    std::vector<uint32_t> ids_to_destroy;
    const auto presenter = presenter_;

    if (state_ != EngineState::ShuttingDown) {
        ids_to_destroy.reserve(test_windows_.size());
        for (const auto& [id, rec] : test_windows_) {
            (void)rec;
            ids_to_destroy.push_back(id);
            pending_events.push_back(EngineEvent{
                .type = EngineEventType::TestWindowClosed,
                .state = state_,
                .window_id = id,
                .timestamp_us = now_us,
                .error = ErrorCode::Ok,
                .detail = "Closed during engine shutdown",
            });
        }
        test_windows_.clear();
        attached_surfaces_.clear();
        state_ = EngineState::ShuttingDown;

        pending_events.push_back(EngineEvent{
            .type = EngineEventType::StateChanged,
            .state = state_,
            .window_id = 0,
            .timestamp_us = now_us,
            .error = ErrorCode::Ok,
            .detail = "Engine shutting down",
        });
    }

    res.ok = true;
    res.error = ErrorCode::Ok;
    res.message = "shutting_down";
    res.status = BuildSnapshotLocked();

    if (presenter && !ids_to_destroy.empty()) {
        lock.unlock();
        for (const uint32_t id : ids_to_destroy) {
            presenter->DestroyWindow(id);
        }
        lock.lock();
    }

    return res;
}

EngineStatusSnapshot EngineController::BuildSnapshotLocked() const {
    EngineStatusSnapshot snap;
    snap.state = state_;
    snap.active_test_windows = static_cast<uint32_t>(test_windows_.size());
    const uint64_t now_us = clock_->NowUs();
    snap.uptime_us = now_us >= start_us_ ? (now_us - start_us_) : 0;
    snap.open_window_ids.reserve(test_windows_.size());
    for (const auto& [id, rec] : test_windows_) {
        (void)rec;
        snap.open_window_ids.push_back(id);
    }
    return snap;
}

void EngineController::EmitEvents(const std::vector<EngineEvent>& events) {
    if (events.empty()) {
        return;
    }
    EventCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = event_cb_;
    }
    if (!cb) {
        return;
    }
    for (const auto& ev : events) {
        cb(ev);
    }
}

} // namespace paneshift::core
