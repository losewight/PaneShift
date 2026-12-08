#pragma once

#include "paneshift/core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace paneshift::core {

inline constexpr size_t kIpcFrameHeaderBytes = 4U;
inline constexpr size_t kMaxIpcFrameBytes = 4U * 1024U * 1024U; // 4 MiB
inline constexpr size_t kAuthTokenHexLength = 64U;              // 256-bit hex

enum class IpcFrameExtractStatus : uint8_t {
    Ok = 0,
    NeedMoreData = 1,
    InvalidFrame = 2,
};

struct ParsedIpcRequest {
    bool is_auth = false;
    uint64_t request_id = 0;
    std::string token;
    EngineCommand command;
};

/// Returns true iff token is exactly 64 ASCII hexadecimal characters.
[[nodiscard]] bool IsValidHexToken(std::string_view token) noexcept;

/// Normalizes a valid 64-hex token to lowercase. Returns false if invalid.
[[nodiscard]] bool NormalizeHexToken(std::string_view token, std::string& out_normalized);

/// Constant-time comparison of two 64-hex tokens (case-insensitive for ASCII hex).
[[nodiscard]] bool ConstantTimeHexTokenEquals(std::string_view expected_hex,
                                              std::string_view candidate_hex) noexcept;

/// Encodes a JSON payload into [uint32_be payload_len][UTF-8 JSON] format.
[[nodiscard]] ErrorCode EncodeIpcFrame(std::string_view json_payload,
                                       std::vector<uint8_t>& out_frame);

/// Attempts to extract one length-prefixed JSON frame from rx_buffer, erasing consumed bytes.
[[nodiscard]] IpcFrameExtractStatus TryExtractIpcFrame(std::vector<uint8_t>& rx_buffer,
                                                       std::string& out_json_payload);

/// Parses a single JSON IPC request message.
[[nodiscard]] ErrorCode ParseIpcRequestJson(std::string_view json_text,
                                            ParsedIpcRequest& out_req,
                                            std::string& out_error);

[[nodiscard]] std::string SerializeReadyLineJson(uint16_t port);

[[nodiscard]] std::string SerializeAuthResponseJson(bool ok,
                                                    uint64_t request_id,
                                                    std::string_view message,
                                                    ErrorCode error = ErrorCode::Ok);

[[nodiscard]] std::string SerializeCommandResponseJson(CommandOp op,
                                                       uint64_t request_id,
                                                       const CommandResult& result);

[[nodiscard]] std::string SerializeEngineEventJson(const EngineEvent& ev);

[[nodiscard]] std::string_view ToString(EngineState state) noexcept;
[[nodiscard]] std::string_view ToString(CommandOp op) noexcept;
[[nodiscard]] std::string_view ToString(EngineEventType type) noexcept;

} // namespace paneshift::core
