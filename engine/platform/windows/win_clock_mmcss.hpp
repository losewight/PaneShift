#pragma once

#include "paneshift/core/clock.hpp"

#include <cstdint>

namespace paneshift::platform::windows {

/// Returns monotonic microseconds using Windows QueryPerformanceCounter.
[[nodiscard]] uint64_t QpcNowUs() noexcept;

/// IClock implementation backed by QueryPerformanceCounter.
class WinClock final : public core::IClock {
public:
    [[nodiscard]] uint64_t NowUs() const noexcept override;
};

/// RAII wrapper for timeBeginPeriod / timeEndPeriod.
class ScopedTimerResolution {
public:
    explicit ScopedTimerResolution(uint32_t period_ms = 1) noexcept;
    ~ScopedTimerResolution();

    ScopedTimerResolution(const ScopedTimerResolution&) = delete;
    ScopedTimerResolution& operator=(const ScopedTimerResolution&) = delete;
    ScopedTimerResolution(ScopedTimerResolution&&) = delete;
    ScopedTimerResolution& operator=(ScopedTimerResolution&&) = delete;

    [[nodiscard]] bool IsActive() const noexcept { return active_; }

private:
    uint32_t period_ms_ = 1;
    bool active_ = false;
};

/// RAII wrapper for MMCSS thread priority boost (e.g. L"Games").
class ScopedMmcssThread {
public:
    explicit ScopedMmcssThread(const wchar_t* task_name = L"Games") noexcept;
    ~ScopedMmcssThread();

    ScopedMmcssThread(const ScopedMmcssThread&) = delete;
    ScopedMmcssThread& operator=(const ScopedMmcssThread&) = delete;
    ScopedMmcssThread(ScopedMmcssThread&&) = delete;
    ScopedMmcssThread& operator=(ScopedMmcssThread&&) = delete;

    [[nodiscard]] bool IsActive() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] unsigned long TaskIndex() const noexcept { return task_index_; }

private:
    void* handle_ = nullptr;
    unsigned long task_index_ = 0;
};

} // namespace paneshift::platform::windows
