#include "win_clock_mmcss.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <avrt.h>
#include <timeapi.h>

namespace paneshift::platform::windows {
namespace {

uint64_t QueryQpcFrequency() noexcept {
    LARGE_INTEGER freq{};
    ::QueryPerformanceFrequency(&freq);
    return freq.QuadPart > 0 ? static_cast<uint64_t>(freq.QuadPart) : 1ULL;
}

} // namespace

uint64_t QpcNowUs() noexcept {
    static const uint64_t kFreq = QueryQpcFrequency();
    LARGE_INTEGER counter{};
    ::QueryPerformanceCounter(&counter);
    const auto ticks = static_cast<uint64_t>(counter.QuadPart);
    const uint64_t whole_seconds = ticks / kFreq;
    const uint64_t remainder_ticks = ticks % kFreq;
    return whole_seconds * 1'000'000ULL + (remainder_ticks * 1'000'000ULL) / kFreq;
}

uint64_t WinClock::NowUs() const noexcept {
    return QpcNowUs();
}

ScopedTimerResolution::ScopedTimerResolution(uint32_t period_ms) noexcept
    : period_ms_(period_ms) {
    if (period_ms_ > 0 && ::timeBeginPeriod(period_ms_) == TIMERR_NOERROR) {
        active_ = true;
    }
}

ScopedTimerResolution::~ScopedTimerResolution() {
    if (active_) {
        ::timeEndPeriod(period_ms_);
    }
}

ScopedMmcssThread::ScopedMmcssThread(const wchar_t* task_name) noexcept {
    if (task_name != nullptr) {
        DWORD idx = 0;
        HANDLE h = ::AvSetMmThreadCharacteristicsW(task_name, &idx);
        if (h != nullptr) {
            handle_ = static_cast<void*>(h);
            task_index_ = static_cast<unsigned long>(idx);
        }
    }
}

ScopedMmcssThread::~ScopedMmcssThread() {
    if (handle_ != nullptr) {
        ::AvRevertMmThreadCharacteristics(static_cast<HANDLE>(handle_));
    }
}

} // namespace paneshift::platform::windows
