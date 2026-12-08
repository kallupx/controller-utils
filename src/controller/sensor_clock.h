#pragma once
#include <cstddef>
#include <cstdint>
#include <array>
#include <optional>
#include <utility>

namespace ct {
class SensorClock {
    std::array<std::pair<double, double>, 512> points_{};
    size_t next_ = 0, count_ = 0;
    unsigned since_fit_ = 0;
    double fit_residual_ = 0;
    std::optional<double> fit_offset_;

  public:
    size_t size() const {
        return count_;
    }
    double last_received() const {
        return points_[(next_ + points_.size() - 1) % points_.size()].second;
    }
    std::optional<uint64_t> last_tick, modulus;
    uint64_t elapsed = 0;
    std::optional<double> scale, offset, timestamp;
    std::optional<double> add(uint64_t tick, double received,
                              uint64_t clock_modulus = uint64_t(1) << 32);
};
} // namespace ct
