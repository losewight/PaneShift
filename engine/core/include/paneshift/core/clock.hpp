#pragma once

#include <chrono>
#include <cstdint>

namespace paneshift::core {

/// Platform-independent monotonic microsecond clock abstraction.
class IClock {
public:
    virtual ~IClock() = default;
    [[nodiscard]] virtual uint64_t NowUs() const noexcept = 0;
};

/// Default cross-platform clock backed by std::chrono::steady_clock.
class SteadyClock final : public IClock {
public:
    [[nodiscard]] uint64_t NowUs() const noexcept override {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now).count());
    }
};

} // namespace paneshift::core
