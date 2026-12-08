#pragma once

#include "paneshift/core/clock.hpp"
#include "paneshift/core/engine_controller.hpp"
#include "paneshift/core/types.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace paneshift::platform::windows {

/// Reads the 64-hex (256-bit) auth token from STD_INPUT_HANDLE, validates/normalizes
/// it to lowercase, wipes temporary buffers, and immediately closes stdin.
[[nodiscard]] bool ReadAuthTokenFromStdin(std::string& out_normalized_token,
                                          std::string& out_error);

/// Loopback TCP JSON IPC server for Phase 0 control-plane communication.
/// Binds 127.0.0.1:0, enforces first-frame constant-time token auth, routes commands
/// to EngineController, forwards engine events, and emits 500ms telemetry ticks.
class WinIpcServer final {
public:
    using TelemetryCollector = std::function<std::vector<core::WindowTelemetryStats>()>;
    using ShutdownCallback = std::function<void()>;

    WinIpcServer(core::EngineController& controller,
                 std::shared_ptr<core::IClock> clock,
                 std::string auth_token_hex,
                 TelemetryCollector telemetry_collector = {},
                 ShutdownCallback on_shutdown_requested = {},
                 bool emit_stdout_ready = true);
    ~WinIpcServer();

    WinIpcServer(const WinIpcServer&) = delete;
    WinIpcServer& operator=(const WinIpcServer&) = delete;
    WinIpcServer(WinIpcServer&&) = delete;
    WinIpcServer& operator=(WinIpcServer&&) = delete;

    [[nodiscard]] bool Start();
    void Stop();

    [[nodiscard]] uint16_t BoundPort() const noexcept {
        return bound_port_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool IsRunning() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

private:
    struct ClientConnection;

    void IoThreadMain();
    void QueueOutboundJson(std::string_view json_payload);
    void FlushClientSend(ClientConnection& client);

    core::EngineController& controller_;
    std::shared_ptr<core::IClock> clock_;
    std::string auth_token_hex_;
    TelemetryCollector telemetry_collector_;
    ShutdownCallback on_shutdown_requested_;
    bool emit_stdout_ready_ = true;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> shutdown_signaled_{false};
    std::atomic<uint16_t> bound_port_{0};

    uintptr_t listen_sock_ = ~uintptr_t{0};
    bool wsa_initialized_ = false;
    std::thread io_thread_;

    std::mutex event_mutex_;
    std::deque<std::vector<uint8_t>> pending_events_;
    bool has_authenticated_client_ = false;
};

} // namespace paneshift::platform::windows
