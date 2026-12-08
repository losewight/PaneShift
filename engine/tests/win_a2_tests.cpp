#include "paneshift/core/engine_controller.hpp"
#include "paneshift/core/ipc_protocol.hpp"
#include "win_clock_mmcss.hpp"
#include "win_ipc_server.hpp"
#include "win_presenter.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace paneshift::platform::windows::tests {
namespace {

SOCKET ConnectLoopback(uint16_t port) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }
    DWORD timeout_ms = 3000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(port);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

bool SendJsonFrame(SOCKET s, const nlohmann::json& j) {
    std::vector<uint8_t> frame;
    if (core::EncodeIpcFrame(j.dump(), frame) != core::ErrorCode::Ok) {
        return false;
    }
    size_t sent_total = 0;
    while (sent_total < frame.size()) {
        const int n = ::send(
            s,
            reinterpret_cast<const char*>(frame.data() + sent_total),
            static_cast<int>(frame.size() - sent_total),
            0);
        if (n <= 0) {
            return false;
        }
        sent_total += static_cast<size_t>(n);
    }
    return true;
}

bool RecvJsonFrame(SOCKET s, std::vector<uint8_t>& rx_buf, nlohmann::json& out) {
    while (true) {
        std::string payload;
        const auto st = core::TryExtractIpcFrame(rx_buf, payload);
        if (st == core::IpcFrameExtractStatus::Ok) {
            out = nlohmann::json::parse(payload, nullptr, false);
            return !out.is_discarded();
        }
        if (st == core::IpcFrameExtractStatus::InvalidFrame) {
            return false;
        }
        uint8_t tmp[4096];
        const int n = ::recv(s, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
        if (n <= 0) {
            return false;
        }
        rx_buf.insert(rx_buf.end(), tmp, tmp + n);
    }
}

TEST(WinIpcServerTests, RejectsForgedTokenAndServesAuthenticatedClient) {
    const std::string token =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string forged =
        "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";

    auto clock = std::make_shared<WinClock>();
    core::EngineController controller(clock);
    std::atomic<bool> shutdown_cb_fired{false};

    WinIpcServer server(
        controller,
        clock,
        token,
        []() {
            return std::vector<core::WindowTelemetryStats>{
                core::WindowTelemetryStats{.window_id = 1, .fps = 60.0},
            };
        },
        [&]() { shutdown_cb_fired.store(true, std::memory_order_release); },
        false);

    ASSERT_TRUE(server.Start());
    const uint16_t port = server.BoundPort();
    ASSERT_GT(port, 0U);

    // 1. Forged token must be disconnected immediately.
    {
        SOCKET bad_sock = ConnectLoopback(port);
        ASSERT_NE(bad_sock, INVALID_SOCKET);
        ASSERT_TRUE(SendJsonFrame(bad_sock, {{"op", "auth"}, {"request_id", 1}, {"token", forged}}));
        std::vector<uint8_t> rx;
        nlohmann::json dummy;
        EXPECT_FALSE(RecvJsonFrame(bad_sock, rx, dummy));
        ::closesocket(bad_sock);
    }

    // 2. Non-auth first frame must be disconnected immediately.
    {
        SOCKET unauth_sock = ConnectLoopback(port);
        ASSERT_NE(unauth_sock, INVALID_SOCKET);
        ASSERT_TRUE(SendJsonFrame(unauth_sock, {{"op", "get_status"}, {"request_id", 1}}));
        std::vector<uint8_t> rx;
        nlohmann::json dummy;
        EXPECT_FALSE(RecvJsonFrame(unauth_sock, rx, dummy));
        ::closesocket(unauth_sock);
    }

    // 3. Valid auth -> get_status + open_test_window + close_test_window + shutdown.
    SOCKET good_sock = ConnectLoopback(port);
    ASSERT_NE(good_sock, INVALID_SOCKET);
    std::vector<uint8_t> rx;
    nlohmann::json msg;

    ASSERT_TRUE(SendJsonFrame(good_sock, {{"op", "auth"}, {"request_id", 1}, {"token", token}}));
    ASSERT_TRUE(RecvJsonFrame(good_sock, rx, msg));
    EXPECT_EQ(msg["op"].get<std::string>(), "auth");
    EXPECT_TRUE(msg["ok"].get<bool>());

    // Forged probe while authenticated client is active must NOT drop the active client.
    {
        SOCKET probe_sock = ConnectLoopback(port);
        ASSERT_NE(probe_sock, INVALID_SOCKET);
        ASSERT_TRUE(SendJsonFrame(probe_sock, {{"op", "auth"}, {"request_id", 99}, {"token", forged}}));
        std::vector<uint8_t> probe_rx;
        nlohmann::json probe_msg;
        EXPECT_FALSE(RecvJsonFrame(probe_sock, probe_rx, probe_msg));
        ::closesocket(probe_sock);
    }

    ASSERT_TRUE(SendJsonFrame(good_sock, {{"op", "get_status"}, {"request_id", 2}}));
    bool got_status = false;
    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(RecvJsonFrame(good_sock, rx, msg));
        if (msg.value("type", "") == "response" && msg.value("op", "") == "get_status") {
            got_status = true;
            EXPECT_TRUE(msg["ok"].get<bool>());
            EXPECT_EQ(msg["status"]["state"].get<std::string>(), "idle");
            break;
        }
    }
    EXPECT_TRUE(got_status);

    ASSERT_TRUE(SendJsonFrame(good_sock, {{"op", "shutdown"}, {"request_id", 3}}));
    bool got_shutdown = false;
    for (int i = 0; i < 8; ++i) {
        if (!RecvJsonFrame(good_sock, rx, msg)) {
            break;
        }
        if (msg.value("type", "") == "response" && msg.value("op", "") == "shutdown") {
            got_shutdown = true;
            EXPECT_TRUE(msg["ok"].get<bool>());
            break;
        }
    }
    EXPECT_TRUE(got_shutdown);
    ::closesocket(good_sock);

    for (int i = 0; i < 40 && !shutdown_cb_fired.load(std::memory_order_acquire); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(shutdown_cb_fired.load(std::memory_order_acquire));

    server.Stop();
}

TEST(WinIpcServerTests, ShutdownFollowedByImmediateCloseStillDrainsFrame) {
    const std::string token =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    auto clock = std::make_shared<WinClock>();
    core::EngineController controller(clock);
    std::atomic<bool> shutdown_cb_fired{false};

    WinIpcServer server(
        controller,
        clock,
        token,
        {},
        [&]() { shutdown_cb_fired.store(true, std::memory_order_release); },
        false);

    ASSERT_TRUE(server.Start());
    const uint16_t port = server.BoundPort();
    ASSERT_GT(port, 0U);

    SOCKET sock = ConnectLoopback(port);
    ASSERT_NE(sock, INVALID_SOCKET);
    std::vector<uint8_t> rx;
    nlohmann::json msg;

    ASSERT_TRUE(SendJsonFrame(sock, {{"op", "auth"}, {"request_id", 1}, {"token", token}}));
    ASSERT_TRUE(RecvJsonFrame(sock, rx, msg));
    ASSERT_TRUE(msg["ok"].get<bool>());

    // Send shutdown and immediately close socket without waiting for response.
    ASSERT_TRUE(SendJsonFrame(sock, {{"op", "shutdown"}, {"request_id", 2}}));
    ::closesocket(sock);

    for (int i = 0; i < 60 && !shutdown_cb_fired.load(std::memory_order_acquire); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(shutdown_cb_fired.load(std::memory_order_acquire));

    server.Stop();
}

TEST(WinPresenterTests, FramelessWindowCreateAndTeardownSmoke) {
    WinPresenter presenter;
    core::WindowNode node;
    node.window_id = 1;
    node.logical_w = 320.0F;
    node.logical_h = 240.0F;
    node.title = "PaneShift Smoke Window";

    ASSERT_TRUE(presenter.CreateOrUpdateWindow(node, core::PresenterCallbacks{}));
    EXPECT_EQ(presenter.ActiveWindowCount(), 1U);

    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const auto stats = presenter.CollectTelemetry();
    ASSERT_EQ(stats.size(), 1U);
    EXPECT_EQ(stats[0].window_id, 1U);
    EXPECT_EQ(stats[0].width, 320U);
    EXPECT_EQ(stats[0].height, 240U);

    presenter.DestroyWindow(1U);
    EXPECT_EQ(presenter.ActiveWindowCount(), 0U);
}

} // namespace
} // namespace paneshift::platform::windows::tests
