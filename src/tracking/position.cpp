#include "position.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ct {
namespace {
constexpr double optical_coast_range = .35;
}
void InertialPosition::sample(double timestamp, const Vector3 &force, double angular_speed) {
    if (!std::isfinite(timestamp) || !finite(force) ||
        std::any_of(force.begin(), force.end(), [](double v) { return std::abs(v) >= 100; }) ||
        !std::isfinite(angular_speed) || angular_speed < 0)
        throw std::invalid_argument("invalid inertial position sample");
    if (!time) {
        time = timestamp;
        if (position) {
            history.push_back({timestamp, {*position, *velocity}});
            if (history.size() > 512)
                history.pop_front();
        }
        return;
    }
    const double dt = timestamp - *time;
    if (dt <= 0)
        throw std::invalid_argument("inertial position sample gap");
    time = timestamp;
    if (dt > .05) {
        acceleration = {};
        stationary = false;
        history.clear();
        if (position) {
            velocity = Vector3{};
            history.push_back({timestamp, {*position, *velocity}});
        }
        return;
    }
    if (!observations.empty() && timestamp - observations.back().time > .25)
        stationary = false;
    const bool quiet = stationary && angular_speed < .07 && distance(force, bias) < .4;
    if (quiet)
        bias = add(bias, scale(subtract(force, bias), 1 - std::exp(-dt / 1.5)));
    const double gain = 1 - std::exp(-dt / .02);
    acceleration = add(acceleration, scale(subtract(subtract(force, bias), acceleration), gain));
    if (!position)
        return;
    const auto &anchor = observations.back();
    const double age = timestamp - anchor.time;
    const double loss = std::clamp((age - .065) / .45, 0., 1.);
    const double magnitude = norm(acceleration);
    const double floor = .08 + .42 * loss;
    Vector3 applied{};
    if (magnitude >= floor)
        applied = scale(acceleration, 1 - floor / magnitude);
    Vector3 next{};
    if (quiet)
        velocity = Vector3{};
    else {
        const double damping = loss ? std::exp(-dt * loss * (norm(applied) > .15 ? 2 : 5)) : 1;
        next = scale(add(*velocity, scale(applied, dt)), damping);
        next = scale(next, 1 / std::max(1., norm(next) / 2));
    }
    position = add(*position, scale(add(*velocity, next), dt / 2));
    velocity = next;
    const double separation = distance(*position, anchor.position);
    if (separation > optical_coast_range) {
        const auto outward = scale(subtract(*position, anchor.position), 1 / separation);
        position = add(anchor.position, scale(outward, optical_coast_range));
        velocity = subtract(next, scale(outward, std::max(0., dot(next, outward))));
    }
    history.push_back({timestamp, {*position, *velocity}});
    if (history.size() > 512)
        history.pop_front();
}
void InertialPosition::correct_bearing(double timestamp, const Vector3 &origin, const Vector3 &ray,
                                       const Vector3 &emitter, double received) {
    const auto past = at(timestamp);
    if (!past || observations.empty() || timestamp - observations.back().time > .8)
        return;
    const auto from_camera = subtract(add(past->position, emitter), origin);
    const double depth = dot(from_camera, ray);
    const auto transverse = subtract(scale(ray, depth), from_camera);
    if (depth < .07 || depth > 1.5 || norm(transverse) > .07)
        return;
    const auto anchor = observations.back().position;
    const auto correction = scale(transverse, .16);
    if (distance(add(*position, correction), anchor) > optical_coast_range)
        return;
    const auto old_display = *value(received);
    for (auto entry = history.rbegin(); entry != history.rend() && entry->time >= timestamp;
         ++entry)
        entry->state.position = add(entry->state.position, correction);
    position = history.back().state.position;
    blend.reset();
    blend = Blend{received, subtract(old_display, *value(received)), std::max(.035, smoothing)};
}
std::optional<InertialPosition::State> InertialPosition::at(double timestamp) const {
    if (history.empty() || !std::isfinite(timestamp))
        return {};
    if (history.size() == 1 || timestamp < history.front().time || timestamp >= history.back().time)
        return std::abs(timestamp - history.back().time) < 1e-8
                   ? std::optional<State>(history.back().state)
                   : std::nullopt;
    for (size_t i = history.size(); i > 1; --i) {
        const auto &first = history[i - 2], &second = history[i - 1];
        if (timestamp < first.time || timestamp > second.time || (timestamp == first.time && i > 2))
            continue;
        const double fraction = (timestamp - first.time) / (second.time - first.time);
        State result;
        for (size_t k = 0; k < 3; ++k) {
            result.position[k] = first.state.position[k] +
                                 fraction * (second.state.position[k] - first.state.position[k]);
            result.velocity[k] = first.state.velocity[k] +
                                 fraction * (second.state.velocity[k] - first.state.velocity[k]);
        }
        return result;
    }
    return {};
}
std::optional<Vector3> InertialPosition::value(double now) const {
    if (!position)
        return {};
    const double dt = std::clamp(now - *time, 0., .03);
    auto result = add(*position, scale(*velocity, dt));
    if (blend) {
        const double remaining =
            std::max(0., 1 - std::max(0., now - blend->started) / blend->duration);
        result = add(result, scale(blend->offset, remaining));
    }
    return result;
}
bool InertialPosition::observe(double timestamp, const Vector3 &point, double received) {
    if (!std::isfinite(timestamp) || !std::isfinite(received) ||
        !(received - timestamp >= -.02 && received - timestamp <= .15) || !finite(point) ||
        std::any_of(point.begin(), point.end(), [](double v) { return std::abs(v) >= 20; }))
        throw std::invalid_argument("invalid inertial position observation");
    if (!observations.empty() && timestamp <= observations.back().time)
        throw std::invalid_argument("inertial observations must increase");
    if (!time || timestamp > *time + .02)
        return false;
    if (!position) {
        position = point;
        velocity = Vector3{};
        observations.push_back({timestamp, point});
        history.push_back({*time, {*position, *velocity}});
        if (history.size() > 512)
            history.pop_front();
        return true;
    }
    const auto past = at(timestamp);
    if (!past)
        return false;
    const double previous = observations.back().time;
    const bool returning = timestamp - previous > .15;
    const auto error = subtract(point, past->position);
    if (norm(error) > (returning ? 1.5 : .25))
        return false;
    const auto old_display = value(received);
    if (returning)
        observations.clear();
    observations.push_back({timestamp, point});
    if (observations.size() > 24)
        observations.pop_front();
    std::array<const Observation *, 24> window{};
    size_t count = 0, recent = 0;
    for (auto entry = observations.rbegin();
         entry != observations.rend() && timestamp - entry->time <= .3; ++entry) {
        window[count++] = &*entry;
        if (timestamp - entry->time <= .14)
            ++recent;
    }
    const double span = timestamp - window[count - 1]->time;
    stationary = span >= .22 && count >= 6 && norm(acceleration) < .35 &&
                 std::all_of(
                     window.begin(), window.begin() + count,
                     [&](const auto *entry) { return distance(entry->position, point) < .006; });
    const double tau = smoothing * (stationary ? 2 : 1);
    const double gain = returning || tau == 0 ? 1 : 1 - std::exp(-(timestamp - previous) / tau);
    const auto correction = scale(error, gain);
    Vector3 velocity_correction{};
    // Older optical positions lag velocity changes during short movements.
    if (returning)
        velocity_correction = scale(past->velocity, -std::min(1., norm(error) / .20));
    if (timestamp - window[recent - 1]->time > .08) {
        double mean = 0;
        for (size_t i = 0; i < recent; ++i)
            mean += window[i]->time;
        mean /= recent;
        double variance = 0;
        Vector3 measured{};
        for (size_t i = 0; i < recent; ++i) {
            const auto *entry = window[i];
            const double dt = entry->time - mean;
            variance += dt * dt;
            for (size_t k = 0; k < 3; ++k)
                measured[k] += dt * entry->position[k];
        }
        measured = scale(measured, 1 / variance);
        if (stationary)
            measured = {};
        if (norm(measured) < 2)
            velocity_correction = scale(subtract(measured, past->velocity), .3);
    }
    for (auto entry = history.rbegin(); entry != history.rend() && entry->time >= timestamp;
         ++entry) {
        entry->state.position = add(add(entry->state.position, correction),
                                    scale(velocity_correction, entry->time - timestamp));
        entry->state.velocity = add(entry->state.velocity, velocity_correction);
    }
    position = history.back().state.position;
    velocity = history.back().state.velocity;
    blend.reset();
    const double duration = std::max(returning ? .15 : 0., smoothing);
    if (duration)
        blend = Blend{received, subtract(*old_display, *value(received)), duration};
    return true;
}
} // namespace ct
