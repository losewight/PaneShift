#include "paneshift/core/types.hpp"

namespace paneshift::core {
namespace {

constexpr void WriteBe16(uint8_t* dst, uint16_t value) noexcept {
    dst[0] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    dst[1] = static_cast<uint8_t>(value & 0xFFU);
}

constexpr void WriteBe32(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    dst[1] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    dst[3] = static_cast<uint8_t>(value & 0xFFU);
}

constexpr void WriteBe64(uint8_t* dst, uint64_t value) noexcept {
    WriteBe32(dst, static_cast<uint32_t>(value >> 32U));
    WriteBe32(dst + 4, static_cast<uint32_t>(value & 0xFFFFFFFFULL));
}

constexpr uint16_t ReadBe16(const uint8_t* src) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(src[0]) << 8U) |
                                 static_cast<uint16_t>(src[1]));
}

constexpr uint32_t ReadBe32(const uint8_t* src) noexcept {
    return (static_cast<uint32_t>(src[0]) << 24U) |
           (static_cast<uint32_t>(src[1]) << 16U) |
           (static_cast<uint32_t>(src[2]) << 8U) |
           static_cast<uint32_t>(src[3]);
}

constexpr uint64_t ReadBe64(const uint8_t* src) noexcept {
    return (static_cast<uint64_t>(ReadBe32(src)) << 32U) |
           static_cast<uint64_t>(ReadBe32(src + 4));
}

constexpr bool IsValidPacketType(uint8_t raw_type) noexcept {
    return raw_type >= static_cast<uint8_t>(MediaPacketType::Video) &&
           raw_type <= static_cast<uint8_t>(MediaPacketType::Audio);
}

} // namespace

ErrorCode EncodeMediaHeader(const MediaHeader& hdr,
                            std::span<uint8_t> out,
                            size_t* bytes_written) noexcept {
    if (bytes_written != nullptr) {
        *bytes_written = 0;
    }
    if (out.size() < kMediaHeaderWireSize) {
        return ErrorCode::BufferTooSmall;
    }
    if (hdr.magic != kMediaMagic) {
        return ErrorCode::InvalidArgument;
    }
    if (hdr.version == 0 || hdr.version > 0x0FU) {
        return ErrorCode::UnsupportedVersion;
    }
    const auto raw_type = static_cast<uint8_t>(hdr.type);
    if (!IsValidPacketType(raw_type) || raw_type > 0x0FU) {
        return ErrorCode::InvalidArgument;
    }
    if (hdr.total_slices == 0 || hdr.slice_idx >= hdr.total_slices) {
        return ErrorCode::InvalidArgument;
    }

    uint8_t* buf = out.data();
    WriteBe16(buf + 0, hdr.magic);
    buf[2] = static_cast<uint8_t>(((hdr.version & 0x0FU) << 4U) | (raw_type & 0x0FU));
    buf[3] = static_cast<uint8_t>(hdr.codec);
    WriteBe32(buf + 4, hdr.window_id);
    WriteBe16(buf + 8, hdr.stream_epoch);
    WriteBe16(buf + 10, hdr.flags);
    WriteBe16(buf + 12, hdr.slice_idx);
    WriteBe16(buf + 14, hdr.total_slices);
    WriteBe32(buf + 16, hdr.frame_seq);
    WriteBe64(buf + 20, hdr.pts_us);
    WriteBe16(buf + 28, hdr.content_w);
    WriteBe16(buf + 30, hdr.content_h);

    if (bytes_written != nullptr) {
        *bytes_written = kMediaHeaderWireSize;
    }
    return ErrorCode::Ok;
}

ErrorCode EncodeMediaHeader(const MediaHeader& hdr,
                            MediaHeaderWireBytes& out) noexcept {
    return EncodeMediaHeader(hdr, std::span<uint8_t>(out.data(), out.size()));
}

ErrorCode DecodeMediaHeader(std::span<const uint8_t> in,
                            MediaHeader& out) noexcept {
    if (in.size() < kMediaHeaderWireSize) {
        return ErrorCode::BufferTooSmall;
    }

    const uint8_t* buf = in.data();
    const uint16_t magic = ReadBe16(buf + 0);
    if (magic != kMediaMagic) {
        return ErrorCode::ProtocolError;
    }

    const uint8_t ver_type = buf[2];
    const auto version = static_cast<uint8_t>((ver_type >> 4U) & 0x0FU);
    if (version != kMediaProtocolVersion) {
        return ErrorCode::UnsupportedVersion;
    }

    const auto raw_type = static_cast<uint8_t>(ver_type & 0x0FU);
    if (!IsValidPacketType(raw_type)) {
        return ErrorCode::ProtocolError;
    }

    const uint16_t slice_idx = ReadBe16(buf + 12);
    const uint16_t total_slices = ReadBe16(buf + 14);
    if (total_slices == 0 || slice_idx >= total_slices) {
        return ErrorCode::ProtocolError;
    }

    out.magic = magic;
    out.version = version;
    out.type = static_cast<MediaPacketType>(raw_type);
    out.codec = static_cast<MediaCodec>(buf[3]);
    out.window_id = ReadBe32(buf + 4);
    out.stream_epoch = ReadBe16(buf + 8);
    out.flags = ReadBe16(buf + 10);
    out.slice_idx = slice_idx;
    out.total_slices = total_slices;
    out.frame_seq = ReadBe32(buf + 16);
    out.pts_us = ReadBe64(buf + 20);
    out.content_w = ReadBe16(buf + 28);
    out.content_h = ReadBe16(buf + 30);
    return ErrorCode::Ok;
}

} // namespace paneshift::core
