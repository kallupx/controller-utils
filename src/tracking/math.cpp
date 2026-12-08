#include "math.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ct {
bool finite(const Vector3 &value) {
    return std::all_of(value.begin(), value.end(), [](double v) { return std::isfinite(v); });
}
bool finite(const Quaternion &value) {
    return std::all_of(value.begin(), value.end(), [](double v) { return std::isfinite(v); });
}
Quaternion integrate(const Quaternion &q, const Vector3 &angular_velocity, double dt) {
    if (!(dt > 0 && dt < .05) || !std::isfinite(dt) || !finite(q) || !finite(angular_velocity) ||
        std::abs(dot(q, q) - 1) > .001 || norm(angular_velocity) > 100)
        throw std::invalid_argument("invalid orientation sample");
    const double speed = norm(angular_velocity);
    const double factor = speed ? std::sin(speed * dt / 2) / speed : dt / 2;
    auto result = multiply(q, {std::cos(speed * dt / 2), angular_velocity[0] * factor,
                               angular_velocity[1] * factor, angular_velocity[2] * factor});
    const double magnitude = std::sqrt(dot(result, result));
    for (auto &value : result)
        value /= magnitude;
    return result;
}
Vector3 translation(const RigidPose &pose) {
    return {pose[3], pose[7], pose[11]};
}
void validate_pose(const RigidPose &pose) {
    if (!std::all_of(pose.begin(), pose.end(), [](double v) { return std::isfinite(v); }))
        throw std::invalid_argument("invalid rigid pose");
    const std::array<Vector3, 3> axes{
        {{pose[0], pose[4], pose[8]}, {pose[1], pose[5], pose[9]}, {pose[2], pose[6], pose[10]}}};
    for (const auto &axis : axes)
        if (std::abs(dot(axis, axis) - 1) > .001)
            throw std::invalid_argument("pose rotation must be right-handed and orthonormal");
    if (std::abs(dot(axes[0], axes[1])) > .001 || std::abs(dot(axes[0], axes[2])) > .001 ||
        std::abs(dot(axes[1], axes[2])) > .001 || dot(cross(axes[0], axes[1]), axes[2]) < .999)
        throw std::invalid_argument("pose rotation must be right-handed and orthonormal");
}
Vector3 transform_point(const RigidPose &pose, const Vector3 &point) {
    validate_pose(pose);
    if (!finite(point))
        throw std::invalid_argument("invalid 3D point");
    Vector3 result{};
    for (size_t i = 0; i < 3; ++i) {
        for (size_t j = 0; j < 3; ++j)
            result[i] += pose[i * 4 + j] * point[j];
        result[i] += pose[i * 4 + 3];
    }
    return result;
}
RigidPose inverse_pose(const RigidPose &pose) {
    validate_pose(pose);
    RigidPose result{};
    for (size_t i = 0; i < 3; ++i) {
        for (size_t j = 0; j < 3; ++j)
            result[i * 4 + j] = pose[j * 4 + i];
        result[i * 4 + 3] =
            -(result[i * 4] * pose[3] + result[i * 4 + 1] * pose[7] + result[i * 4 + 2] * pose[11]);
    }
    return result;
}
Quaternion quaternion(const RigidPose &pose) {
    validate_pose(pose);
    const double trace = pose[0] + pose[5] + pose[10];
    if (trace > 0) {
        const double s = std::sqrt(trace + 1) * 2;
        return {.25 * s, (pose[9] - pose[6]) / s, (pose[2] - pose[8]) / s, (pose[4] - pose[1]) / s};
    }
    size_t i = 0;
    for (size_t axis = 1; axis < 3; ++axis)
        if (pose[axis * 4 + axis] > pose[i * 4 + i])
            i = axis;
    const size_t j = (i + 1) % 3, k = (i + 2) % 3;
    const double s = std::sqrt(1 + pose[i * 4 + i] - pose[j * 4 + j] - pose[k * 4 + k]) * 2;
    Quaternion q{(pose[k * 4 + j] - pose[j * 4 + k]) / s, 0, 0, 0};
    q[i + 1] = .25 * s;
    q[j + 1] = (pose[j * 4 + i] + pose[i * 4 + j]) / s;
    q[k + 1] = (pose[k * 4 + i] + pose[i * 4 + k]) / s;
    return q;
}
RigidPose rigid_pose(const Quaternion &q, const Vector3 &position) {
    const auto [w, x, y, z] = q;
    return {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),     position[0],
            2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),     position[1],
            2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y), position[2]};
}
Quaternion interpolate(const Quaternion &first, const Quaternion &second, double a, double cosine) {
    Quaternion q{};
    for (size_t k = 0; k < 4; ++k)
        q[k] = (1 - a) * first[k] + a * second[k] * (cosine >= 0 ? 1 : -1);
    const double magnitude = std::sqrt(dot(q, q));
    for (auto &value : q)
        value /= magnitude;
    return q;
}
void PoseHistory::add(double timestamp, const std::optional<RigidPose> &pose) {
    if (!std::isfinite(timestamp) || (!samples.empty() && timestamp <= samples.back().time))
        throw std::invalid_argument("head-pose time must increase");
    if (!pose) {
        samples.clear();
        return;
    }
    samples.push_back({timestamp, *pose, quaternion(*pose)});
    if (samples.size() > 256)
        samples.pop_front();
}
std::optional<RigidPose> PoseHistory::at(double timestamp) const {
    if (const auto sample = interpolate_at(timestamp))
        return rigid_pose(sample->orientation, sample->position);
    return {};
}
std::optional<PoseHistory::Interpolated> PoseHistory::interpolate_at(double timestamp) const {
    if (!std::isfinite(timestamp))
        throw std::invalid_argument("invalid camera exposure time");
    if (samples.size() < 2 || timestamp < samples.front().time || timestamp > samples.back().time)
        return {};
    for (size_t i = samples.size() - 1; i > 0; --i) {
        const auto &first = samples[i - 1], &second = samples[i];
        if (timestamp < first.time || (timestamp == first.time && i > 1))
            continue;
        const double cosine = dot(first.orientation, second.orientation);
        if (second.time - first.time > .05 || std::abs(cosine) < CosPiOverEight ||
            distance(translation(first.pose), translation(second.pose)) > .2)
            return {};
        const double a = (timestamp - first.time) / (second.time - first.time);
        const auto q = interpolate(first.orientation, second.orientation, a, cosine);
        return Interpolated{
            ct::add(scale(translation(first.pose), 1 - a), scale(translation(second.pose), a)), q};
    }
    return {};
}
} // namespace ct
