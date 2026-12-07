#include "paneshift/core/clock.hpp"
#include "paneshift/core/engine_controller.hpp"
#include "paneshift/core/key_code.hpp"
#include "paneshift/core/ring_buffer.hpp"
#include "paneshift/core/types.hpp"

#ifdef _WIN32
#include "win_clock_mmcss.hpp"
#include "win_paths.hpp"
#endif

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace paneshift::core::tests {
namespace {

class FakeClock final : public IClock {
public:
    void SetNowUs(uint64_t now_us) noexcept { now_us_.store(now_us, std::memory_order_relaxed); }
    void AdvanceUs(uint64_t delta_us) noexcept { now_us_.fetch_add(delta_us, std::memory_order_relaxed); }
    [[nodiscard]] uint64_t NowUs() const noexcept override {
        return now_us_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<uint64_t> now_us_{1'000'000ULL};
};

class FakePaths final : public IPlatformPaths {
public:
    [[nodiscard]] std::filesystem::path ConfigDir() const override { return "/tmp/paneshift/config"; }
    [[nodiscard]] std::filesystem::path CacheDir() const override { return "/tmp/paneshift/cache"; }
    [[nodiscard]] std::filesystem::path LogDir() const override { return "/tmp/paneshift/logs"; }
};

TEST(MediaHeaderTests, RoundTripAndBigEndianLayout) {
    MediaHeader in;
    in.magic = kMediaMagic;
    in.version = kMediaProtocolVersion;
    in.type = MediaPacketType::Video;
    in.codec = MediaCodec::H264;
    in.window_id = 0x12345678U;
    in.stream_epoch = 42U;
    in.flags = media_flags::kKeyframe | media_flags::kConfigSpsPps |
               media_flags::kEndOfFrame | media_flags::kHasExtHeader;
    in.slice_idx = 300U;    // Explicitly > 255 to exercise 16-bit slice indexing
    in.total_slices = 1024U;
    in.frame_seq = 0xABCDEF01U;
    in.pts_us = 0x0123456789ABCDEFULL;
    in.content_w = 801U;    // Odd dimensions (video cropping check)
    in.content_h = 603U;

    MediaHeaderWireBytes wire{};
    ASSERT_EQ(EncodeMediaHeader(in, wire), ErrorCode::Ok);

    // Byte-by-byte big-endian verification
    EXPECT_EQ(wire[0], 0x50U);
    EXPECT_EQ(wire[1], 0x53U);
    EXPECT_EQ(wire[2], 0x11U); // version=1, type=1(Video)
    EXPECT_EQ(wire[3], 0x01U); // codec=1(H264)
    EXPECT_EQ(wire[4], 0x12U);
    EXPECT_EQ(wire[5], 0x34U);
    EXPECT_EQ(wire[6], 0x56U);
    EXPECT_EQ(wire[7], 0x78U);
    EXPECT_EQ(wire[12], 0x01U); // slice_idx 300 = 0x012C
    EXPECT_EQ(wire[13], 0x2CU);
    EXPECT_EQ(wire[14], 0x04U); // total_slices 1024 = 0x0400
    EXPECT_EQ(wire[15], 0x00U);
    EXPECT_EQ(wire[20], 0x01U); // pts_us MSB
    EXPECT_EQ(wire[27], 0xEFU); // pts_us LSB

    MediaHeader out{};
    ASSERT_EQ(DecodeMediaHeader(wire, out), ErrorCode::Ok);
    EXPECT_EQ(out.magic, in.magic);
    EXPECT_EQ(out.version, in.version);
    EXPECT_EQ(out.type, in.type);
    EXPECT_EQ(out.codec, in.codec);
    EXPECT_EQ(out.window_id, in.window_id);
    EXPECT_EQ(out.stream_epoch, in.stream_epoch);
    EXPECT_EQ(out.flags, in.flags);
    EXPECT_EQ(out.slice_idx, in.slice_idx);
    EXPECT_EQ(out.total_slices, in.total_slices);
    EXPECT_EQ(out.frame_seq, in.frame_seq);
    EXPECT_EQ(out.pts_us, in.pts_us);
    EXPECT_EQ(out.content_w, in.content_w);
    EXPECT_EQ(out.content_h, in.content_h);
}

TEST(MediaHeaderTests, RejectsInvalidAndTruncatedInputs) {
    MediaHeader valid;
    MediaHeaderWireBytes wire{};
    ASSERT_EQ(EncodeMediaHeader(valid, wire), ErrorCode::Ok);

    // Truncated buffer
    std::array<uint8_t, 31> short_buf{};
    EXPECT_EQ(EncodeMediaHeader(valid, short_buf), ErrorCode::BufferTooSmall);
    MediaHeader decoded{};
    EXPECT_EQ(DecodeMediaHeader(std::span<const uint8_t>(wire).first(31), decoded),
              ErrorCode::BufferTooSmall);

    // Wrong magic
    auto bad_magic = wire;
    bad_magic[1] = 0x54U;
    EXPECT_EQ(DecodeMediaHeader(bad_magic, decoded), ErrorCode::ProtocolError);

    // Unsupported wire version (e.g. version=2)
    auto bad_ver = wire;
    bad_ver[2] = static_cast<uint8_t>((2U << 4U) | 1U);
    EXPECT_EQ(DecodeMediaHeader(bad_ver, decoded), ErrorCode::UnsupportedVersion);

    // Zero wire version
    auto zero_ver = wire;
    zero_ver[2] = 0x01U;
    EXPECT_EQ(DecodeMediaHeader(zero_ver, decoded), ErrorCode::UnsupportedVersion);

    // Invalid slice bounds
    auto bad_slices = wire;
    bad_slices[12] = 0x00U;
    bad_slices[13] = 0x01U; // slice_idx = 1
    bad_slices[14] = 0x00U;
    bad_slices[15] = 0x01U; // total_slices = 1
    EXPECT_EQ(DecodeMediaHeader(bad_slices, decoded), ErrorCode::ProtocolError);

    MediaHeader invalid_enc = valid;
    invalid_enc.total_slices = 0;
    EXPECT_EQ(EncodeMediaHeader(invalid_enc, wire), ErrorCode::InvalidArgument);
}

TEST(SpscRingBufferTests, CapacityBoundsAndMoveOnlyDestruction) {
    struct CounterGuard {
        std::atomic<int>* alive_count = nullptr;
        int id = 0;
        CounterGuard() = default;
        CounterGuard(std::atomic<int>* counter, int val) : alive_count(counter), id(val) {
            if (alive_count != nullptr) {
                alive_count->fetch_add(1, std::memory_order_relaxed);
            }
        }
        CounterGuard(CounterGuard&& other) noexcept
            : alive_count(other.alive_count), id(other.id) {
            other.alive_count = nullptr;
        }
        CounterGuard& operator=(CounterGuard&& other) noexcept {
            if (this != &other) {
                if (alive_count != nullptr) {
                    alive_count->fetch_sub(1, std::memory_order_relaxed);
                }
                alive_count = other.alive_count;
                id = other.id;
                other.alive_count = nullptr;
            }
            return *this;
        }
        ~CounterGuard() {
            if (alive_count != nullptr) {
                alive_count->fetch_sub(1, std::memory_order_relaxed);
            }
        }
        CounterGuard(const CounterGuard&) = delete;
        CounterGuard& operator=(const CounterGuard&) = delete;
    };

    std::atomic<int> alive{0};
    {
        SpscRingBuffer<CounterGuard, 4> ring;
        EXPECT_TRUE(ring.EmptyApprox());
        EXPECT_TRUE(ring.TryEmplace(&alive, 1));
        EXPECT_TRUE(ring.TryEmplace(&alive, 2));
        EXPECT_TRUE(ring.TryEmplace(&alive, 3));
        EXPECT_TRUE(ring.TryEmplace(&alive, 4));
        EXPECT_FALSE(ring.TryEmplace(&alive, 5)); // Full
        EXPECT_EQ(alive.load(), 4);

        CounterGuard popped;
        ASSERT_TRUE(ring.TryPop(popped));
        EXPECT_EQ(popped.id, 1);
        EXPECT_EQ(alive.load(), 4); // 3 in ring + 1 in popped
    }
    EXPECT_EQ(alive.load(), 0); // Remaining 3 destroyed on ring destruction
}

TEST(SpscRingBufferTests, MillionItemsConcurrentTransfer) {
    constexpr uint64_t kCount = 1'000'000ULL;
    SpscRingBuffer<uint64_t, 1024> ring;
    std::atomic<bool> start{false};

    std::thread producer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        for (uint64_t i = 0; i < kCount; ++i) {
            while (!ring.TryPush(i)) {
                std::this_thread::yield();
            }
        }
    });

    uint64_t expected = 0;
    bool order_ok = true;
    std::thread consumer([&]() {
        start.store(true, std::memory_order_release);
        uint64_t value = 0;
        while (expected < kCount) {
            if (ring.TryPop(value)) {
                if (value != expected) {
                    order_ok = false;
                    break;
                }
                ++expected;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    EXPECT_TRUE(order_ok);
    EXPECT_EQ(expected, kCount);
    EXPECT_TRUE(ring.EmptyApprox());
}

EngineCommand MakeCommand(CommandOp op,
                          uint32_t window_id = 0,
                          uint32_t width = 1280,
                          uint32_t height = 720,
                          std::string title = {}) {
    EngineCommand cmd;
    cmd.op = op;
    cmd.window_id = window_id;
    cmd.width = width;
    cmd.height = height;
    cmd.title = std::move(title);
    return cmd;
}

TEST(EngineControllerTests, StateTransitionsAndReentrantEvents) {
    auto clock = std::make_shared<FakeClock>();
    auto paths = std::make_shared<FakePaths>();
    EngineController controller(clock, paths);

    std::vector<EngineEvent> events;
    controller.SetEventCallback([&](const EngineEvent& ev) {
        events.push_back(ev);
        // Re-entrancy check: calling HandleCommand inside event callback must not deadlock
        const auto snap = controller.HandleCommand(MakeCommand(CommandOp::GetStatus));
        EXPECT_TRUE(snap.ok);
    });

    clock->AdvanceUs(250'000ULL);
    auto st = controller.HandleCommand(MakeCommand(CommandOp::GetStatus));
    ASSERT_TRUE(st.ok);
    EXPECT_EQ(st.status.state, EngineState::Idle);
    EXPECT_EQ(st.status.uptime_us, 250'000ULL);
    EXPECT_EQ(st.status.active_test_windows, 0U);

    // Open first test window -> Idle -> ClientConnected
    auto open_cmd1 = MakeCommand(CommandOp::OpenTestWindow, 0, 1280, 720, "Test1");
    open_cmd1.request_id = 1;
    auto open1 = controller.HandleCommand(open_cmd1);
    ASSERT_TRUE(open1.ok);
    EXPECT_EQ(open1.window_id, 1U);
    EXPECT_EQ(open1.status.state, EngineState::ClientConnected);
    EXPECT_EQ(open1.status.active_test_windows, 1U);

    // Duplicate explicit ID rejected
    auto dup = controller.HandleCommand(
        MakeCommand(CommandOp::OpenTestWindow, open1.window_id, 640, 480));
    EXPECT_FALSE(dup.ok);
    EXPECT_EQ(dup.error, ErrorCode::AlreadyExists);

    // Open second test window with explicit ID
    auto open2 = controller.HandleCommand(
        MakeCommand(CommandOp::OpenTestWindow, 10, 800, 600));
    ASSERT_TRUE(open2.ok);
    EXPECT_EQ(open2.window_id, 10U);
    EXPECT_EQ(open2.status.active_test_windows, 2U);

    // Attach & user close window 1
    int dummy_surface = 42;
    controller.AttachNativeSurface(open1.window_id, &dummy_surface);
    controller.NotifyWindowClosedByUser(open1.window_id);
    EXPECT_EQ(controller.CurrentState(), EngineState::ClientConnected);

    // Close missing window
    auto missing = controller.HandleCommand(MakeCommand(CommandOp::CloseTestWindow, 999));
    EXPECT_FALSE(missing.ok);
    EXPECT_EQ(missing.error, ErrorCode::NotFound);

    // Close remaining window -> returns to Idle
    auto close2 = controller.HandleCommand(MakeCommand(CommandOp::CloseTestWindow, 10));
    ASSERT_TRUE(close2.ok);
    EXPECT_EQ(close2.status.state, EngineState::Idle);
    EXPECT_EQ(close2.status.active_test_windows, 0U);

    // Shutdown transitions and rejects further opens
    auto shut = controller.HandleCommand(MakeCommand(CommandOp::Shutdown));
    ASSERT_TRUE(shut.ok);
    EXPECT_EQ(shut.status.state, EngineState::ShuttingDown);

    auto after_shut = controller.HandleCommand(
        MakeCommand(CommandOp::OpenTestWindow, 0, 640, 480));
    EXPECT_FALSE(after_shut.ok);
    EXPECT_EQ(after_shut.error, ErrorCode::InvalidState);

    EXPECT_GE(events.size(), 5U);
}

TEST(HidKeyCodeTests, ModifierClassification) {
    EXPECT_TRUE(IsModifierKey(HidKeyCode::LeftControl));
    EXPECT_TRUE(IsModifierKey(HidKeyCode::RightGui));
    EXPECT_FALSE(IsModifierKey(HidKeyCode::A));
    EXPECT_FALSE(IsModifierKey(HidKeyCode::Enter));
    EXPECT_EQ(ToHidUsage(HidKeyCode::A), 0x04U);
}

#ifdef _WIN32
TEST(WinPlatformTests, ClockMmcssAndPathsSmoke) {
    platform::windows::ScopedTimerResolution timer_res(1);
    platform::windows::ScopedMmcssThread mmcss(L"Games");
    platform::windows::WinClock clock;

    const uint64_t t0 = clock.NowUs();
    const uint64_t t1 = clock.NowUs();
    EXPECT_GE(t1, t0);

    platform::windows::WinDesktopPaths paths;
    EXPECT_EQ(paths.ConfigDir().filename(), "config");
    EXPECT_EQ(paths.CacheDir().filename(), "cache");
    EXPECT_EQ(paths.LogDir().filename(), "logs");
    EXPECT_EQ(paths.BaseDir().filename(), "PaneShift");
}
#endif

} // namespace
} // namespace paneshift::core::tests
