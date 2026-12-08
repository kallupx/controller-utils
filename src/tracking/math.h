#pragma once
#include "controller/report.h"
#include <array>
#include <cmath>
#include <deque>
#include <optional>

namespace ct {
using RigidPose = std::array<double, 12>;
inline double dot(const Vector3 &a, const Vector3 &b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
inline double dot(const Quaternion &a, const Quaternion &b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}
inline double norm(const Vector3 &value) {
    return std::sqrt(dot(value, value));
}
inline Vector3 cross(const Vector3 &a, const Vector3 &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
inline Vector3 add(const Vector3 &a, const Vector3 &b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}
inline Vector3 subtract(const Vector3 &a, const Vector3 &b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}
inline Vector3 scale(const Vector3 &value, double factor) {
    return {value[0] * factor, value[1] * factor, value[2] * factor};
}
inline double distance(const Vector3 &a, const Vector3 &b) {
    return norm(subtract(a, b));
}
bool finite(const Vector3 &value);
bool finite(const Quaternion &value);
inline Quaternion multiply(const Quaternion &a, const Quaternion &b) {
    const auto [w, x, y, z] = a;
    const auto [v, i, j, k] = b;
    return {w * v - x * i - y * j - z * k, w * i + x * v + y * k - z * j,
            w * j - x * k + y * v + z * i, w * k + x * j - y * i + z * v};
}
inline Quaternion conjugate(const Quaternion &value) {
    return {value[0], -value[1], -value[2], -value[3]};
}
inline Vector3 rotate(const Quaternion &q, const Vector3 &value) {
    const Vector3 axis{q[1], q[2], q[3]};
    const auto t = scale(cross(axis, value), 2.);
    return add(value, add(scale(t, q[0]), cross(axis, t)));
}
inline constexpr double CosPiOverEight = .9238795325112867;
Quaternion interpolate(const Quaternion &a, const Quaternion &b, double fraction, double cosine);
Quaternion integrate(const Quaternion &q, const Vector3 &angular_velocity, double dt);
void validate_pose(const RigidPose &pose);
Vector3 transform_point(const RigidPose &pose, const Vector3 &point);
RigidPose inverse_pose(const RigidPose &pose);
Quaternion quaternion(const RigidPose &pose);
RigidPose rigid_pose(const Quaternion &q, const Vector3 &position);
Vector3 translation(const RigidPose &pose);

class PoseHistory {
  public:
    struct Sample {
        double time;
        RigidPose pose;
        Quaternion orientation;
    };
    struct Interpolated {
        Vector3 position;
        Quaternion orientation;
    };
    std::deque<Sample> samples;
    void add(double timestamp, const std::optional<RigidPose> &pose);
    std::optional<RigidPose> at(double timestamp) const;
    std::optional<Interpolated> interpolate_at(double timestamp) const;
};
} // namespace ct
