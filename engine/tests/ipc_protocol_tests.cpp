#include "paneshift/core/engine_controller.hpp"
#include "paneshift/core/ipc_protocol.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace paneshift::core::tests {
namespace {

class MockWindowPresenter final : public IWindowPresenter {
public:
    bool next_create_result = true;
    std::vector<WindowNode> created_windows;
    std::vector<uint32_t> destroyed_windows;
    std::map<uint32_t, PresenterCallbacks> callbacks_by_window;

    bool CreateOrUpdateWindow(const WindowNode& info,
                              PresenterCallbacks callbacks) override {
        if (!next_create_result) {
            return false;
        }
        created_windows.push_back(info);
        callbacks_by_window[info.window_id] = std::move(callbacks);
        return true;
    }

    void PresentVideoFrame(uint32_t, const DecodedFrameView&) override {}
    void PresentAlphaImage(uint32_t, const AlphaImageFrame&) override {}
    void UpdateCursor(const CursorShape&) override {}

    void DestroyWindow(uint32_t window_id) override {
        destroyed_windows.push_back(window_id);
        callbacks_by_window.erase(window_id);
    }

    void SimulateUserClose(uint32_t window_id) {
        if (const auto it = callbacks_by_window.find(window_id);
            it != callbacks_by_window.end() && it->second.on_window_closed_by_user) {
            auto cb = it->second.on_window_closed_by_user;
            callbacks_by_window.erase(it);
            cb(window_id);
        }
    }
};

TEST(IpcProtocolTests, TokenValidationAndConstantTimeCompare) {
    const std::string lower = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string upper = "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
    std::string wrong_last = lower;
    wrong_last.back() = 'e';

    EXPECT_TRUE(IsValidHexToken(lower));
    EXPECT_TRUE(IsValidHexToken(upper));
    EXPECT_FALSE(IsValidHexToken("0123"));
    EXPECT_FALSE(IsValidHexToken(lower + "00"));

    std::string non_hex = lower;
    non_hex[10] = 'g';
    EXPECT_FALSE(IsValidHexToken(non_hex));

    std::string normalized;
    EXPECT_TRUE(NormalizeHexToken(upper, normalized));
    EXPECT_EQ(normalized, lower);
    EXPECT_FALSE(NormalizeHexToken(non_hex, normalized));
    EXPECT_TRUE(normalized.empty());

    EXPECT_TRUE(ConstantTimeHexTokenEquals(lower, upper));
    EXPECT_FALSE(ConstantTimeHexTokenEquals(lower, wrong_last));
    EXPECT_FALSE(ConstantTimeHexTokenEquals(lower, non_hex));
    EXPECT_FALSE(ConstantTimeHexTokenEquals(lower, "short"));
}

TEST(IpcProtocolTests, LengthPrefixedFramingHandlesFragmentsAndRejectsBounds) {
    const std::string p1 = R"({"op":"auth","request_id":1,"token":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
    const std::string p2 = R"({"op":"get_status","request_id":2})";

    std::vector<uint8_t> f1;
    std::vector<uint8_t> f2;
    ASSERT_EQ(EncodeIpcFrame(p1, f1), ErrorCode::Ok);
    ASSERT_EQ(EncodeIpcFrame(p2, f2), ErrorCode::Ok);

    std::vector<uint8_t> empty_err;
    EXPECT_EQ(EncodeIpcFrame("", empty_err), ErrorCode::InvalidArgument);

    std::vector<uint8_t> stream;
    stream.insert(stream.end(), f1.begin(), f1.end());
    stream.insert(stream.end(), f2.begin(), f2.end());

    std::vector<uint8_t> rx;
    std::vector<std::string> extracted;
    for (size_t i = 0; i < stream.size(); i += 5) {
        const size_t end = std::min(stream.size(), i + 5);
        rx.insert(rx.end(), stream.begin() + static_cast<std::ptrdiff_t>(i),
                  stream.begin() + static_cast<std::ptrdiff_t>(end));
        while (true) {
            std::string msg;
            const auto st = TryExtractIpcFrame(rx, msg);
            if (st == IpcFrameExtractStatus::NeedMoreData) {
                break;
            }
            ASSERT_EQ(st, IpcFrameExtractStatus::Ok);
            extracted.push_back(std::move(msg));
        }
    }

    ASSERT_EQ(extracted.size(), 2U);
    EXPECT_EQ(extracted[0], p1);
    EXPECT_EQ(extracted[1], p2);
    EXPECT_TRUE(rx.empty());

    // Zero-length frame rejected
    std::vector<uint8_t> zero_hdr{0, 0, 0, 0};
    std::string dummy;
    EXPECT_EQ(TryExtractIpcFrame(zero_hdr, dummy), IpcFrameExtractStatus::InvalidFrame);

    // > 4 MiB frame rejected
    std::vector<uint8_t> huge_hdr{0x00, 0x40, 0x00, 0x01};
    EXPECT_EQ(TryExtractIpcFrame(huge_hdr, dummy), IpcFrameExtractStatus::InvalidFrame);
}

TEST(IpcProtocolTests, JsonRequestAndTelemetrySerialization) {
    ParsedIpcRequest req;
    std::string err;

    ASSERT_EQ(ParseIpcRequestJson(
                  R"({"op":"open_test_window","request_id":9,"width":801,"height":603,"title":"Odd"})",
                  req,
                  err),
              ErrorCode::Ok);
    EXPECT_FALSE(req.is_auth);
    EXPECT_EQ(req.request_id, 9ULL);
    EXPECT_EQ(req.command.op, CommandOp::OpenTestWindow);
    EXPECT_EQ(req.command.width, 801U);
    EXPECT_EQ(req.command.height, 603U);
    EXPECT_EQ(req.command.title, "Odd");

    EXPECT_EQ(ParseIpcRequestJson(R"({"op":"close_test_window"})", req, err),
              ErrorCode::InvalidArgument);
    EXPECT_EQ(ParseIpcRequestJson(R"({"op":"unknown_op"})", req, err),
              ErrorCode::InvalidArgument);
    EXPECT_EQ(ParseIpcRequestJson(R"(not-json)", req, err),
              ErrorCode::ProtocolError);

    const auto ready = nlohmann::json::parse(SerializeReadyLineJson(51234));
    EXPECT_TRUE(ready["ready"].get<bool>());
    EXPECT_EQ(ready["port"].get<uint16_t>(), 51234U);

    EngineEvent tick;
    tick.type = EngineEventType::TelemetryTick;
    tick.state = EngineState::ClientConnected;
    tick.timestamp_us = 999999ULL;
    tick.status.state = EngineState::ClientConnected;
    tick.status.active_test_windows = 1;
    tick.status.open_window_ids = {1};
    tick.window_telemetry.push_back(WindowTelemetryStats{
        .window_id = 1,
        .fps = 60.0,
        .avg_interval_ms = 16.667,
        .jitter_stddev_ms = 0.11,
        .max_interval_ms = 16.95,
        .frame_count = 300,
        .width = 1280,
        .height = 720,
    });

    const auto tick_json = nlohmann::json::parse(SerializeEngineEventJson(tick));
    EXPECT_EQ(tick_json["event"].get<std::string>(), "telemetry_tick");
    ASSERT_EQ(tick_json["windows"].size(), 1U);
    EXPECT_NEAR(tick_json["windows"][0]["jitter_stddev_ms"].get<double>(), 0.11, 1e-6);
}

TEST(EngineControllerPresenterTests, CoordinatesPresenterLifecycleAndRollback) {
    auto presenter = std::make_shared<MockWindowPresenter>();
    EngineController controller(std::make_shared<SteadyClock>(), nullptr, presenter);

    std::vector<EngineEventType> seen_events;
    controller.SetEventCallback([&](const EngineEvent& ev) {
        seen_events.push_back(ev.type);
    });

    // Presenter failure rolls back state and window table cleanly.
    presenter->next_create_result = false;
    EngineCommand open_fail;
    open_fail.op = CommandOp::OpenTestWindow;
    open_fail.width = 1280;
    open_fail.height = 720;
    const auto fail_res = controller.HandleCommand(open_fail);
    EXPECT_FALSE(fail_res.ok);
    EXPECT_EQ(fail_res.error, ErrorCode::InternalError);
    EXPECT_EQ(controller.CurrentState(), EngineState::Idle);
    EXPECT_EQ(fail_res.status.active_test_windows, 0U);

    // Succeed opening window, close it via controller, then open another and simulate user close.
    presenter->next_create_result = true;
    const auto ok_res = controller.HandleCommand(open_fail);
    ASSERT_TRUE(ok_res.ok);
    EXPECT_GT(ok_res.window_id, 0U);
    EXPECT_EQ(controller.CurrentState(), EngineState::ClientConnected);
    ASSERT_EQ(presenter->created_windows.size(), 1U);

    presenter->SimulateUserClose(ok_res.window_id);
    EXPECT_EQ(controller.CurrentState(), EngineState::Idle);
    EXPECT_NE(std::find(seen_events.begin(), seen_events.end(), EngineEventType::WindowClosedByUser),
              seen_events.end());

    // Open and close explicitly via HandleCommand(CloseTestWindow).
    const auto ok_res_close = controller.HandleCommand(open_fail);
    ASSERT_TRUE(ok_res_close.ok);
    EngineCommand close_cmd;
    close_cmd.op = CommandOp::CloseTestWindow;
    close_cmd.window_id = ok_res_close.window_id;
    const auto close_res = controller.HandleCommand(close_cmd);
    ASSERT_TRUE(close_res.ok);
    EXPECT_EQ(controller.CurrentState(), EngineState::Idle);
    ASSERT_EQ(presenter->destroyed_windows.size(), 1U);
    EXPECT_EQ(presenter->destroyed_windows[0], ok_res_close.window_id);

    // Open another window and shut down -> presenter->DestroyWindow called.
    const auto ok_res2 = controller.HandleCommand(open_fail);
    ASSERT_TRUE(ok_res2.ok);
    EngineCommand shut_cmd;
    shut_cmd.op = CommandOp::Shutdown;
    const auto shut_res = controller.HandleCommand(shut_cmd);
    ASSERT_TRUE(shut_res.ok);
    EXPECT_EQ(shut_res.status.state, EngineState::ShuttingDown);
    ASSERT_EQ(presenter->destroyed_windows.size(), 2U);
    EXPECT_EQ(presenter->destroyed_windows[1], ok_res2.window_id);
}

} // namespace
} // namespace paneshift::core::tests
