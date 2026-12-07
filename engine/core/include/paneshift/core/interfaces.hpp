#pragma once

#include "paneshift/core/key_code.hpp"
#include "paneshift/core/types.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace paneshift::core {

struct CapturedSurface {
    void* native_texture = nullptr;
    uint64_t adapter_luid = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t pts_us = 0;
};

struct VideoEncoderConfig {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 60;
    uint32_t bitrate_bps = 8'000'000;
    uint64_t adapter_luid = 0;
    MediaCodec codec = MediaCodec::H264;
    bool low_latency = true;
};

struct VideoDecoderConfig {
    uint32_t width = 0;
    uint32_t height = 0;
    MediaCodec codec = MediaCodec::H264;
    bool low_latency = true;
};

struct EncodedPacket {
    MediaHeader header;
    std::vector<uint8_t> payload;
};

struct DecodedFrameView {
    void* native_texture = nullptr;
    uint32_t content_w = 0;
    uint32_t content_h = 0;
    uint16_t stream_epoch = 0;
    uint64_t pts_us = 0;
};

struct AlphaImageFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t pts_us = 0;
    std::vector<uint8_t> rgba_pixels;
};

struct CursorShape {
    uint64_t shape_hash = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t hotspot_x = 0;
    int32_t hotspot_y = 0;
    bool visible = true;
    std::vector<uint8_t> rgba_pixels;
};

enum class MouseButton : uint8_t {
    None = 0,
    Left = 1,
    Right = 2,
    Middle = 3,
    X1 = 4,
    X2 = 5,
};

enum class MouseEventKind : uint8_t {
    Move = 0,
    Down = 1,
    Up = 2,
    DoubleClick = 3,
};

struct MouseInputEvent {
    uint32_t window_id = 0;
    MouseEventKind kind = MouseEventKind::Move;
    MouseButton button = MouseButton::None;
    float norm_x = 0.0F;
    float norm_y = 0.0F;
};

struct ScrollInputEvent {
    uint32_t window_id = 0;
    float norm_x = 0.0F;
    float norm_y = 0.0F;
    float delta_x = 0.0F;
    float delta_y = 0.0F;
};

struct KeyInputEvent {
    uint32_t window_id = 0;
    HidKeyCode hid_usage = HidKeyCode::None;
    bool is_down = false;
    bool is_repeat = false;
};

struct PresenterCallbacks {
    std::function<void(const MouseInputEvent&)> on_mouse;
    std::function<void(const ScrollInputEvent&)> on_scroll;
    std::function<void(const KeyInputEvent&)> on_key;
    std::function<void(uint32_t window_id, std::string_view utf8_text)> on_text_commit;
    std::function<void(uint32_t window_id, float logical_w, float logical_h)> on_resize_requested;
    std::function<void(uint32_t window_id)> on_window_closed_by_user;
};

struct NetInterfaceInfo {
    uint32_t if_index = 0;
    std::string name;
    std::string description;
    std::vector<std::string> ipv4_addrs;
    std::vector<std::string> ipv6_addrs;
    bool is_up = false;
    bool is_virtual = false;
};

// 1. Host window & topology tracker
class IWindowTracker {
public:
    using TopologyCallback = std::function<void(const std::vector<WindowNode>&)>;
    virtual ~IWindowTracker() = default;
    virtual bool Start(TopologyCallback on_changed) = 0;
    virtual void Stop() = 0;
    virtual void SetTrackedProcesses(const std::vector<uint32_t>& pids) = 0;
    virtual void RequestFastResync() = 0;
};

// 2. Host window capture source
class ICaptureSource {
public:
    using FrameCallback = std::function<void(const CapturedSurface&)>;
    virtual ~ICaptureSource() = default;
    virtual bool OpenWindow(uint64_t native_window_id, FrameCallback on_frame) = 0;
    virtual void Close() = 0;
};

// 3. Async hardware video encoder
class IVideoEncoder {
public:
    using PacketCallback = std::function<void(EncodedPacket&&)>;
    virtual ~IVideoEncoder() = default;
    virtual bool Configure(const VideoEncoderConfig& cfg, PacketCallback on_packet) = 0;
    virtual bool PushSurface(const CapturedSurface& surface,
                             uint64_t pts_us,
                             bool force_idr) = 0;
    virtual bool Reconfigure(const VideoEncoderConfig& cfg) = 0;
    virtual void RequestKeyframe() = 0;
    virtual void Flush() = 0;
};

// 4. Async hardware video decoder
class IVideoDecoder {
public:
    using FrameCallback = std::function<void(const DecodedFrameView&)>;
    virtual ~IVideoDecoder() = default;
    virtual bool Configure(const VideoDecoderConfig& cfg,
                           void* direct_native_surface,
                           FrameCallback on_frame) = 0;
    virtual bool PushPacket(const EncodedPacket& pkt) = 0;
    virtual void Flush() = 0;
};

// 5. Client native window presenter
class IWindowPresenter {
public:
    virtual ~IWindowPresenter() = default;
    virtual bool CreateOrUpdateWindow(const WindowNode& info,
                                      PresenterCallbacks callbacks) = 0;
    virtual void PresentVideoFrame(uint32_t window_id,
                                   const DecodedFrameView& frame) = 0;
    virtual void PresentAlphaImage(uint32_t window_id,
                                   const AlphaImageFrame& image) = 0;
    virtual void UpdateCursor(const CursorShape& cursor) = 0;
    virtual void DestroyWindow(uint32_t window_id) = 0;
};

// 6. Host input injector
class IInputInjector {
public:
    virtual ~IInputInjector() = default;
    virtual void InjectMouse(const MouseInputEvent& ev) = 0;
    virtual void InjectScroll(const ScrollInputEvent& ev) = 0;
    virtual void InjectKey(const KeyInputEvent& ev) = 0;
    virtual void InjectTextCommit(uint32_t window_id, std::string_view utf8_text) = 0;
    virtual void ResizeWindow(uint32_t window_id, float logical_w, float logical_h) = 0;
};

// 7. Cross-platform physical interface & bound socket abstraction
class IUdpSocket {
public:
    virtual ~IUdpSocket() = default;
    virtual intptr_t NativeHandle() const = 0;
    virtual uint16_t LocalPort() const = 0;
    virtual int64_t SendTo(std::span<const uint8_t> data,
                           std::string_view remote_ip,
                           uint16_t remote_port) = 0;
    virtual int64_t RecvFrom(std::span<uint8_t> out,
                             std::string& out_remote_ip,
                             uint16_t& out_remote_port) = 0;
    virtual void Close() = 0;
};

class ITcpSocket {
public:
    virtual ~ITcpSocket() = default;
    virtual intptr_t NativeHandle() const = 0;
    virtual int64_t Send(std::span<const uint8_t> data) = 0;
    virtual int64_t Recv(std::span<uint8_t> out) = 0;
    virtual void Close() = 0;
};

class IPlatformNetwork {
public:
    virtual ~IPlatformNetwork() = default;
    virtual std::vector<NetInterfaceInfo> ListPhysicalInterfaces() = 0;
    virtual std::unique_ptr<IUdpSocket> CreateBoundUdpSocket(
        uint32_t if_index,
        std::string_view bind_ip,
        uint16_t port,
        int buf_bytes) = 0;
    virtual std::unique_ptr<ITcpSocket> ConnectTcpBound(
        uint32_t if_index,
        std::string_view bind_ip,
        std::string_view remote_ip,
        uint16_t port) = 0;
};

// 8. Cross-platform transport abstraction
class ITransport {
public:
    using PacketHandler = std::function<void(uint64_t stream_id, std::span<const uint8_t> data)>;
    using DisconnectHandler = std::function<void(ErrorCode reason)>;

    virtual ~ITransport() = default;
    virtual bool SendControl(std::span<const uint8_t> payload) = 0;
    virtual bool SendMedia(uint64_t stream_id,
                           std::span<const uint8_t> packet,
                           bool reliable) = 0;
    virtual void SetHandlers(PacketHandler on_control,
                             PacketHandler on_media,
                             DisconnectHandler on_disconnect) = 0;
    virtual void Close() = 0;
};

// 9. Cross-platform application directory abstraction
class IPlatformPaths {
public:
    virtual ~IPlatformPaths() = default;
    [[nodiscard]] virtual std::filesystem::path ConfigDir() const = 0;
    [[nodiscard]] virtual std::filesystem::path CacheDir() const = 0;
    [[nodiscard]] virtual std::filesystem::path LogDir() const = 0;
};

} // namespace paneshift::core
