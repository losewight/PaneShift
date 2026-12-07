#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace paneshift::core {

/// Cache-line padded lock-free Single-Producer Single-Consumer (SPSC) ring buffer.
/// Capacity must be a power of 2 and >= 2.
template <typename T, size_t Capacity>
class SpscRingBuffer {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "SpscRingBuffer Capacity must be a power of 2 >= 2.");

public:
    SpscRingBuffer() noexcept = default;
    ~SpscRingBuffer() {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_relaxed);
        for (size_t i = tail; i != head; ++i) {
            std::destroy_at(SlotPtr(i & kMask));
        }
    }

    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&) = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&) = delete;

    [[nodiscard]] static constexpr size_t MaxCapacity() noexcept { return Capacity; }

    template <typename... Args>
    [[nodiscard]] bool TryEmplace(Args&&... args) noexcept(
        std::is_nothrow_constructible_v<T, Args...>) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        if ((head - tail) >= Capacity) {
            return false;
        }
        std::construct_at(SlotPtr(head & kMask), std::forward<Args>(args)...);
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool TryPush(const T& value) noexcept(
        std::is_nothrow_copy_constructible_v<T>) {
        return TryEmplace(value);
    }

    [[nodiscard]] bool TryPush(T&& value) noexcept(
        std::is_nothrow_move_constructible_v<T>) {
        return TryEmplace(std::move(value));
    }

    [[nodiscard]] bool TryPop(T& out) noexcept(
        std::is_nothrow_move_assignable_v<T> && std::is_nothrow_destructible_v<T>) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        if (head == tail) {
            return false;
        }
        T* slot = SlotPtr(tail & kMask);
        out = std::move(*slot);
        std::destroy_at(slot);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] size_t SizeApprox() const noexcept {
        const size_t head = head_.load(std::memory_order_acquire);
        const size_t tail = tail_.load(std::memory_order_acquire);
        return head - tail;
    }

    [[nodiscard]] bool EmptyApprox() const noexcept {
        return SizeApprox() == 0;
    }

private:
    static constexpr size_t kMask = Capacity - 1;
    static constexpr size_t kCacheLineBytes = 64;

    struct Slot {
        alignas(T) std::byte storage[sizeof(T)];
    };

    [[nodiscard]] T* SlotPtr(size_t index) noexcept {
        return std::launder(reinterpret_cast<T*>(slots_[index].storage));
    }

    alignas(kCacheLineBytes) std::atomic<size_t> head_{0};
    alignas(kCacheLineBytes) std::atomic<size_t> tail_{0};
    alignas(kCacheLineBytes) std::array<Slot, Capacity> slots_{};
};

} // namespace paneshift::core
