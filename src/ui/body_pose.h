#pragma once
#include "interaction/pose_math.h"
#include "tracking/body_pose.h"
#include <stdexcept>

namespace ct::ui {
struct BodyPose {
    double optical_time = 0, position_time = 0, orientation_time = 0;
    Matrix model = identity();
    BodyPose in_standing(const Matrix &raw_to_standing) const {
        return {optical_time, position_time, orientation_time, multiply(raw_to_standing, model)};
    }
    bool fresh(double now, double max_age = .05) const {
        return optical_time > 0 && now - optical_time >= -.02 && now - position_time >= -.02 &&
               now - position_time <= max_age && now - orientation_time >= -.02 &&
               now - orientation_time <= max_age;
    }
};

inline BodyPose body_pose(const BodyPoseMessage &input, const BodyPose &previous = {}) {
    BodyPose next{input.time, input.position_time, input.orientation_time};
    if (!std::isfinite(next.optical_time) || !std::isfinite(next.position_time) ||
        !std::isfinite(next.orientation_time) || next.optical_time <= 0 ||
        next.orientation_time <= 0 || next.position_time <= 0 ||
        next.optical_time > next.orientation_time + .02 ||
        next.optical_time > next.position_time + .02 || next.optical_time < previous.optical_time ||
        next.orientation_time <= previous.orientation_time ||
        next.position_time <= previous.position_time)
        throw std::runtime_error("unordered renderer timestamps");
    for (size_t i = 0; i < input.position.size(); ++i) {
        const auto value = input.position[i];
        if (!std::isfinite(value) || std::abs(value) > 20)
            throw std::runtime_error("body position outside supported room");
        next.model[12 + i] = static_cast<float>(value);
    }
    const auto norm = dot(input.orientation, input.orientation);
    if (!std::isfinite(norm) || std::abs(norm - 1) > .001)
        throw std::runtime_error("body quaternion must have unit length");
    const auto &[w, x, y, z] = input.orientation;
    next.model[0] = 1 - 2 * (y * y + z * z);
    next.model[4] = 2 * (x * y - z * w);
    next.model[8] = 2 * (x * z + y * w);
    next.model[1] = 2 * (x * y + z * w);
    next.model[5] = 1 - 2 * (x * x + z * z);
    next.model[9] = 2 * (y * z - x * w);
    next.model[2] = 2 * (x * z - y * w);
    next.model[6] = 2 * (y * z + x * w);
    next.model[10] = 1 - 2 * (x * x + y * y);
    (void)inverse_rigid(next.model);
    return next;
}
} // namespace ct::ui
