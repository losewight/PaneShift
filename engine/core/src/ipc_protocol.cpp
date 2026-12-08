#include "paneshift/core/ipc_protocol.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>

namespace paneshift::core {
namespace {

uint8_t DecodeHexNibbleConstantTime(uint8_t ch, uint8_t& valid_mask) noexcept {
    const uint8_t is_digit = static_cast<uint8_t>((ch >= static_cast<uint8_t>('0')) &
                                                  (ch <= static_cast<uint8_t>('9')));
    const uint8_t is_lower = static_cast<uint8_t>((ch >= static_cast<uint8_t>('a')) &
                                                  (ch <= static_cast<uint8_t>('f')));
    const uint8_t is_upper = static_cast<uint8_t>((ch >= static_cast<uint8_t>('A')) &
                                                  (ch <= static_cast<uint8_t>('F')));
    valid_mask &= static_cast<uint8_t>(is_digit | is_lower | is_upper);

    const uint8_t digit_val = static_cast<uint8_t>(ch - static_cast<uint8_t>('0'));
    const uint8_t lower_val = static_cast<uint8_t>(ch - static_cast<uint8_t>('a') + 10U);
    const uint8_t upper_val = static_cast<uint8_t>(ch - static_cast<uint8_t>('A') + 10U);
    return static_cast<uint8_t>((is_digit * digit_val) |
                                (is_lower * lower_val) |
                                (is_upper * upper_val));
}

void WriteBe32(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    dst[1] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    dst[3] = static_cast<uint8_t>(value & 0xFFU);
}

uint32_t ReadBe32(const uint8_t* src) noexcept {
    return (static_cast<uint32_t>(src[0]) << 24U) |
           (static_cast<uint32_t>(src[1]) << 16U) |
           (static_cast<uint32_t>(src[2]) << 8U) |
           static_cast<uint32_t>(src[3]);
}

bool TryReadUint32(const nlohmann::json& obj,
                   const char* key,
                   uint32_t default_val,
                   bool required,
                   uint32_t& out_val,
                   std::string& out_error) {
    const auto it = obj.find(key);
    if (it == obj.end()) {
        if (required) {
            out_error = std::string("Missing required field: ") + key;
            return false;
        }
        out_val = default_val;
        return true;
    }
    if (!it->is_number_unsigned()) {
        out_error = std::string("Field must be an unsigned integer: ") + key;
        return false;
    }
    const uint64_t raw = it->get<uint64_t>();
    if (raw > std::numeric_limits<uint32_t>::max()) {
        out_error = std::string("Field exceeds uint32 range: ") + key;
        return false;
    }
    out_val = static_cast<uint32_t>(raw);
    return true;
}

nlohmann::json StatusToJson(const EngineStatusSnapshot& status) {
    return nlohmann::json{
        {"state", ToString(status.state)},
        {"active_test_windows", status.active_test_windows},
        {"uptime_us", status.uptime_us},
        {"open_window_ids", status.open_window_ids},
    };
}

} // namespace

bool IsValidHexToken(std::string_view token) noexcept {
    if (token.size() != kAuthTokenHexLength) {
        return false;
    }
    uint8_t valid = 1U;
    for (size_t i = 0; i < kAuthTokenHexLength; ++i) {
        (void)DecodeHexNibbleConstantTime(static_cast<uint8_t>(token[i]), valid);
    }
    return valid == 1U;
}

bool NormalizeHexToken(std::string_view token, std::string& out_normalized) {
    if (!IsValidHexToken(token)) {
        out_normalized.clear();
        return false;
    }
    out_normalized.resize(kAuthTokenHexLength);
    for (size_t i = 0; i < kAuthTokenHexLength; ++i) {
        const char ch = token[i];
        out_normalized[i] = (ch >= 'A' && ch <= 'F')
                                ? static_cast<char>(ch - 'A' + 'a')
                                : ch;
    }
    return true;
}

bool ConstantTimeHexTokenEquals(std::string_view expected_hex,
                                std::string_view candidate_hex) noexcept {
    if (expected_hex.size() != kAuthTokenHexLength ||
        candidate_hex.size() != kAuthTokenHexLength) {
        return false;
    }

    volatile uint8_t diff = 0U;
    volatile uint8_t valid = 1U;
    for (size_t i = 0; i < kAuthTokenHexLength; ++i) {
        uint8_t local_valid = valid;
        const uint8_t a = DecodeHexNibbleConstantTime(static_cast<uint8_t>(expected_hex[i]),
                                                      local_valid);
        const uint8_t b = DecodeHexNibbleConstantTime(static_cast<uint8_t>(candidate_hex[i]),
                                                      local_valid);
        valid = local_valid;
        diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a ^ b));
    }
    return (diff == 0U) && (valid == 1U);
}

ErrorCode EncodeIpcFrame(std::string_view json_payload, std::vector<uint8_t>& out_frame) {
    if (json_payload.empty() || json_payload.size() > kMaxIpcFrameBytes) {
        return ErrorCode::InvalidArgument;
    }
    const auto payload_len = static_cast<uint32_t>(json_payload.size());
    out_frame.resize(kIpcFrameHeaderBytes + json_payload.size());
    WriteBe32(out_frame.data(), payload_len);
    std::copy(json_payload.begin(),
              json_payload.end(),
              out_frame.begin() + static_cast<std::ptrdiff_t>(kIpcFrameHeaderBytes));
    return ErrorCode::Ok;
}

IpcFrameExtractStatus TryExtractIpcFrame(std::vector<uint8_t>& rx_buffer,
                                           std::string& out_json_payload) {
    out_json_payload.clear();
    if (rx_buffer.size() < kIpcFrameHeaderBytes) {
        return IpcFrameExtractStatus::NeedMoreData;
    }

    const uint32_t payload_len = ReadBe32(rx_buffer.data());
    if (payload_len == 0U || payload_len > kMaxIpcFrameBytes) {
        return IpcFrameExtractStatus::InvalidFrame;
    }

    const size_t total_len = kIpcFrameHeaderBytes + static_cast<size_t>(payload_len);
    if (rx_buffer.size() < total_len) {
        return IpcFrameExtractStatus::NeedMoreData;
    }

    out_json_payload.assign(
        reinterpret_cast<const char*>(rx_buffer.data() + kIpcFrameHeaderBytes),
        static_cast<size_t>(payload_len));
    rx_buffer.erase(rx_buffer.begin(),
                    rx_buffer.begin() + static_cast<std::ptrdiff_t>(total_len));
    return IpcFrameExtractStatus::Ok;
}

ErrorCode ParseIpcRequestJson(std::string_view json_text,
                                ParsedIpcRequest& out_req,
                                std::string& out_error) {
    out_req = ParsedIpcRequest{};
    out_error.clear();

    const nlohmann::json doc = nlohmann::json::parse(json_text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        out_error = "Invalid JSON object";
        return ErrorCode::ProtocolError;
    }

    const auto op_it = doc.find("op");
    if (op_it == doc.end() || !op_it->is_string()) {
        out_error = "Missing or non-string 'op' field";
        return ErrorCode::ProtocolError;
    }
    const std::string op = op_it->get<std::string>();

    if (const auto req_it = doc.find("request_id"); req_it != doc.end()) {
        if (!req_it->is_number_unsigned()) {
            out_error = "'request_id' must be an unsigned integer";
            return ErrorCode::ProtocolError;
        }
        out_req.request_id = req_it->get<uint64_t>();
        out_req.command.request_id = out_req.request_id;
    }

    if (op == "auth") {
        const auto tok_it = doc.find("token");
        if (tok_it == doc.end() || !tok_it->is_string()) {
            out_error = "Missing or non-string 'token' field";
            return ErrorCode::ProtocolError;
        }
        out_req.is_auth = true;
        out_req.token = tok_it->get<std::string>();
        return ErrorCode::Ok;
    }

    if (op == "get_status") {
        out_req.command.op = CommandOp::GetStatus;
        return ErrorCode::Ok;
    }

    if (op == "open_test_window") {
        out_req.command.op = CommandOp::OpenTestWindow;
        if (!TryReadUint32(doc, "window_id", 0U, false, out_req.command.window_id, out_error) ||
            !TryReadUint32(doc, "width", 1280U, false, out_req.command.width, out_error) ||
            !TryReadUint32(doc, "height", 720U, false, out_req.command.height, out_error)) {
            return ErrorCode::InvalidArgument;
        }
        if (const auto title_it = doc.find("title"); title_it != doc.end()) {
            if (!title_it->is_string()) {
                out_error = "'title' must be a string";
                return ErrorCode::InvalidArgument;
            }
            out_req.command.title = title_it->get<std::string>();
        }
        return ErrorCode::Ok;
    }

    if (op == "close_test_window") {
        out_req.command.op = CommandOp::CloseTestWindow;
        if (!TryReadUint32(doc, "window_id", 0U, true, out_req.command.window_id, out_error)) {
            return ErrorCode::InvalidArgument;
        }
        return ErrorCode::Ok;
    }

    if (op == "shutdown") {
        out_req.command.op = CommandOp::Shutdown;
        return ErrorCode::Ok;
    }

    out_error = "Unknown op: " + op;
    return ErrorCode::InvalidArgument;
}

std::string SerializeReadyLineJson(uint16_t port) {
    return nlohmann::json{
        {"ready", true},
        {"port", port},
    }
        .dump();
}

std::string SerializeAuthResponseJson(bool ok,
                                      uint64_t request_id,
                                      std::string_view message,
                                      ErrorCode error) {
    return nlohmann::json{
        {"type", "response"},
        {"op", "auth"},
        {"request_id", request_id},
        {"ok", ok},
        {"error_code", static_cast<uint32_t>(error)},
        {"message", message},
    }
        .dump();
}

std::string SerializeCommandResponseJson(CommandOp op,
                                         uint64_t request_id,
                                         const CommandResult& result) {
    return nlohmann::json{
        {"type", "response"},
        {"op", ToString(op)},
        {"request_id", request_id},
        {"ok", result.ok},
        {"error_code", static_cast<uint32_t>(result.error)},
        {"message", result.message},
        {"window_id", result.window_id},
        {"status", StatusToJson(result.status)},
    }
        .dump();
}

std::string SerializeEngineEventJson(const EngineEvent& ev) {
    nlohmann::json j{
        {"type", "event"},
        {"event", ToString(ev.type)},
        {"state", ToString(ev.state)},
        {"window_id", ev.window_id},
        {"timestamp_us", ev.timestamp_us},
        {"error_code", static_cast<uint32_t>(ev.error)},
        {"detail", ev.detail},
    };

    if (ev.type == EngineEventType::TelemetryTick) {
        j["status"] = StatusToJson(ev.status);
        nlohmann::json windows = nlohmann::json::array();
        for (const auto& w : ev.window_telemetry) {
            windows.push_back(nlohmann::json{
                {"window_id", w.window_id},
                {"fps", w.fps},
                {"avg_interval_ms", w.avg_interval_ms},
                {"jitter_stddev_ms", w.jitter_stddev_ms},
                {"max_interval_ms", w.max_interval_ms},
                {"frame_count", w.frame_count},
                {"width", w.width},
                {"height", w.height},
            });
        }
        j["windows"] = std::move(windows);
    }

    return j.dump();
}

std::string_view ToString(EngineState state) noexcept {
    switch (state) {
    case EngineState::Idle:
        return "idle";
    case EngineState::HostRunning:
        return "host_running";
    case EngineState::ClientConnected:
        return "client_connected";
    case EngineState::ShuttingDown:
        return "shutting_down";
    default:
        return "unknown";
    }
}

std::string_view ToString(CommandOp op) noexcept {
    switch (op) {
    case CommandOp::GetStatus:
        return "get_status";
    case CommandOp::OpenTestWindow:
        return "open_test_window";
    case CommandOp::CloseTestWindow:
        return "close_test_window";
    case CommandOp::Shutdown:
        return "shutdown";
    default:
        return "unknown";
    }
}

std::string_view ToString(EngineEventType type) noexcept {
    switch (type) {
    case EngineEventType::StateChanged:
        return "state_changed";
    case EngineEventType::TestWindowOpened:
        return "test_window_opened";
    case EngineEventType::TestWindowClosed:
        return "test_window_closed";
    case EngineEventType::WindowClosedByUser:
        return "window_closed_by_user";
    case EngineEventType::TelemetryTick:
        return "telemetry_tick";
    case EngineEventType::Error:
        return "error";
    default:
        return "unknown";
    }
}

} // namespace paneshift::core
