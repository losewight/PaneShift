#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace paneshift::core {

enum class ErrorCode : uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    InvalidState = 2,
    NotInitialized = 3,
    AlreadyExists = 4,
    NotFound = 5,
    PermissionDenied = 6,
    BufferTooSmall = 7,
    ProtocolError = 8,
    UnsupportedVersion = 9,
    NotImplemented = 10,
    InternalError = 11,
};

enum class WindowKind : uint8_t {
    Main = 0,
    Dialog = 1,
    Menu = 2,
};

enum class EncodingKind : uint8_t {
    VideoH264 = 0,
    ImageRgbaLz4 = 1,
    VideoHevc = 2,
};

struct WindowNode {
    uint32_t window_id = 0;
    uint32_t parent_window_id = 0;
    std::string app_id;
    WindowKind kind = WindowKind::Main;
    EncodingKind encoding_kind = EncodingKind::VideoH264;
    bool focusable = true;
    bool has_alpha = false;
    float rel_x = 0.0F;
    float rel_y = 0.0F;
    float logical_w = 0.0F;
    float logical_h = 0.0F;
    float dpi_scale = 1.0F;
    float caret_x = 0.0F;
    float caret_y = 0.0F;
    bool has_caret = false;
    uint32_t z_order = 0;
    bool is_minimized = false;
    std::string title;
};

inline constexpr uint16_t kMediaMagic = 0x5053; // "PS"
inline constexpr uint8_t kMediaProtocolVersion = 1;
inline constexpr size_t kMediaHeaderWireSize = 32;

using MediaHeaderWireBytes = std::array<uint8_t, kMediaHeaderWireSize>;
static_assert(sizeof(MediaHeaderWireBytes) == 32,
              "MediaHeader wire format must be exactly 32 bytes.");

enum class MediaPacketType : uint8_t {
    Video = 1,
    AlphaImage = 2,
    Audio = 3,
};

enum class MediaCodec : uint8_t {
    Unknown = 0,
    H264 = 1,
    Hevc = 2,
    RgbaLz4 = 3,
    Opus = 4,
};

namespace media_flags {
inline constexpr uint16_t kNone = 0x0000;
inline constexpr uint16_t kKeyframe = 0x0001;
inline constexpr uint16_t kConfigSpsPps = 0x0002;
inline constexpr uint16_t kEndOfFrame = 0x0004;
inline constexpr uint16_t kIsAlphaImage = 0x0008;
inline constexpr uint16_t kHasExtHeader = 0x0010;
} // namespace media_flags

struct MediaHeader {
    uint16_t magic = kMediaMagic;
    uint8_t version = kMediaProtocolVersion;
    MediaPacketType type = MediaPacketType::Video;
    MediaCodec codec = MediaCodec::H264;
    uint32_t window_id = 0;
    uint16_t stream_epoch = 0;
    uint16_t flags = media_flags::kNone;
    uint16_t slice_idx = 0;
    uint16_t total_slices = 1;
    uint32_t frame_seq = 0;
    uint64_t pts_us = 0;
    uint16_t content_w = 0;
    uint16_t content_h = 0;
};

/// Serializes MediaHeader into 32-byte big-endian wire representation.
[[nodiscard]] ErrorCode EncodeMediaHeader(const MediaHeader& hdr,
                                          std::span<uint8_t> out,
                                          size_t* bytes_written = nullptr) noexcept;

/// Convenience overload writing into a fixed 32-byte array.
[[nodiscard]] ErrorCode EncodeMediaHeader(const MediaHeader& hdr,
                                          MediaHeaderWireBytes& out) noexcept;

/// Deserializes and validates a 32-byte big-endian MediaHeader.
[[nodiscard]] ErrorCode DecodeMediaHeader(std::span<const uint8_t> in,
                                          MediaHeader& out) noexcept;

enum class EngineState : uint8_t {
    Idle = 0,
    HostRunning = 1,
    ClientConnected = 2,
    ShuttingDown = 3,
};

enum class CommandOp : uint16_t {
    GetStatus = 1,
    OpenTestWindow = 2,
    CloseTestWindow = 3,
    Shutdown = 4,
};

struct EngineCommand {
    CommandOp op = CommandOp::GetStatus;
    uint64_t request_id = 0;
    uint32_t window_id = 0;
    uint32_t width = 1280;
    uint32_t height = 720;
    std::string title;
};

struct EngineStatusSnapshot {
    EngineState state = EngineState::Idle;
    uint32_t active_test_windows = 0;
    uint64_t uptime_us = 0;
    std::vector<uint32_t> open_window_ids;
};

struct CommandResult {
    bool ok = false;
    ErrorCode error = ErrorCode::Ok;
    std::string message;
    EngineStatusSnapshot status;
    uint32_t window_id = 0;
};

enum class EngineEventType : uint16_t {
    StateChanged = 1,
    TestWindowOpened = 2,
    TestWindowClosed = 3,
    WindowClosedByUser = 4,
    TelemetryTick = 5,
    Error = 6,
};

struct WindowTelemetryStats {
    uint32_t window_id = 0;
    double fps = 0.0;
    double avg_interval_ms = 0.0;
    double jitter_stddev_ms = 0.0;
    double max_interval_ms = 0.0;
    uint64_t frame_count = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct EngineEvent {
    EngineEventType type = EngineEventType::StateChanged;
    EngineState state = EngineState::Idle;
    uint32_t window_id = 0;
    uint64_t timestamp_us = 0;
    ErrorCode error = ErrorCode::Ok;
    std::string detail;
    EngineStatusSnapshot status{};
    std::vector<WindowTelemetryStats> window_telemetry{};
};

} // namespace paneshift::core
