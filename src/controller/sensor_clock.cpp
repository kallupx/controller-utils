#include "sensor_clock.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace ct {
std::optional<double> SensorClock::add(uint64_t tick, double received, uint64_t clock_modulus) {
    if ((clock_modulus != uint64_t(1) << 21 && clock_modulus != uint64_t(1) << 32) ||
        tick >= clock_modulus || !std::isfinite(received))
        throw std::invalid_argument("invalid clock sample");
    if (modulus && *modulus != clock_modulus)
        throw std::invalid_argument("sensor clock format changed; reacquire clock");
    modulus = clock_modulus;
    uint64_t delta = 0;
    if (last_tick) {
        delta = (tick + clock_modulus - *last_tick) % clock_modulus;
        if (!delta)
            return {};
        if (delta >= clock_modulus / 2 || delta > 2000000 || received - last_received() > 1)
            throw std::invalid_argument("sensor clock reset or long input gap; reacquire clock");
        if (received <= last_received())
            throw std::invalid_argument("receive clock must increase");
        elapsed += delta;
    }
    last_tick = tick;
    const double x = elapsed * 1e-6;
    points_[next_] = {x, received};
    next_ = (next_ + 1) % points_.size();
    count_ = std::min(count_ + 1, points_.size());
    const size_t start = (next_ + points_.size() - count_) % points_.size();
    const auto residual = [&](const auto &point) {
        return point.second - (*scale * point.first + fit_offset_.value_or(*offset));
    };
    const double latest = scale ? residual(std::pair{x, received}) : 0;
    ++since_fit_;
    if (count_ >= 100 && x - points_[start].first >= .5 &&
        (!timestamp || since_fit_ >= 16 || std::abs(latest - fit_residual_) > .03)) {
        double earliest = std::numeric_limits<double>::infinity();
        if (scale)
            for (size_t i = 0; i < count_; ++i)
                earliest = std::min(earliest, residual(points_[(start + i) % points_.size()]));
        size_t used = 0;
        double x0 = 0, y0 = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, span = 0;
        for (size_t i = 0; i < count_; ++i) {
            const auto &point = points_[(start + i) % points_.size()];
            if (scale && residual(point) > earliest + .03)
                continue;
            if (!used) {
                x0 = point.first;
                y0 = point.second;
            }
            const double dx = point.first - x0, dy = point.second - y0;
            sx += dx;
            sy += dy;
            sxx += dx * dx;
            sxy += dx * dy;
            span = dx;
            ++used;
        }
        since_fit_ = 0;
        fit_residual_ = latest;
        if (used >= 100 && span >= .5) {
            const double next_scale = (sxy - sx * sy / used) / (sxx - sx * sx / used);
            if (!(next_scale > .8 && next_scale < 1.2))
                throw std::invalid_argument("sensor/host clock rate outside verified range");
            scale = next_scale;
            fit_offset_ = y0 - *scale * x0 + (sy - *scale * sx) / used;
            offset = fit_offset_;
            fit_residual_ = residual(std::pair{x, received});
        }
    }
    if (!scale)
        return {};
    const double target = fit_offset_.value_or(*offset);
    double mapped = *scale * x + target;
    if (timestamp) {
        const double step = delta * 1e-6 * *scale;
        const double continuous =
            std::clamp(mapped, *timestamp + .75 * step, *timestamp + 1.25 * step);
        *offset = target + (continuous - mapped);
        mapped = continuous;
    }
    timestamp = mapped;
    return timestamp;
}
} // namespace ct
