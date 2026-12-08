#pragma once
#include "interaction/pose_math.h"
#include "tracking/body_pose.h"
#include <json-c/json.h>
#include <stdexcept>
#include <string>

namespace ct::ui {
struct BodyPose {
    double optical_time = 0, position_time = 0, orientation_time = 0;
    Matrix model = identity();
    BodyPose in_standing(const Matrix &raw_to_standing) const {
        BodyPose result = *this;
        result.model = multiply(raw_to_standing, model);
        return result;
    }
    bool fresh(double now, double max_age = .05) const {
        return optical_time > 0 && now - optical_time >= -.02 && now - position_time >= -.02 &&
               now - position_time <= max_age && now - orientation_time >= -.02 &&
               now - orientation_time <= max_age;
    }
};

inline double number(json_object *object) {
    if (!object || (json_object_get_type(object) != json_type_double &&
                    json_object_get_type(object) != json_type_int))
        throw std::runtime_error("pose values must be numbers");
    const double value = json_object_get_double(object);
    if (!std::isfinite(value))
        throw std::runtime_error("pose values must be finite");
    return value;
}

inline json_object *field(const json_object *object, const char *key) {
    json_object *value = nullptr;
    if (!json_object_object_get_ex(object, key, &value))
        throw std::runtime_error(std::string("missing pose field: ") + key);
    return value;
}

inline BodyPose body_pose(const BodyPoseMessage &input, const BodyPose &previous = {}) {
    BodyPose next;
    next.optical_time = input.time;
    next.position_time = input.position_time;
    next.orientation_time = input.orientation_time;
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
    double norm = 0;
    for (const auto value : input.orientation)
        norm += value * value;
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

inline void parse_body_pose(const json_object *root, BodyPose &pose) {
    if (!root || json_object_get_type(root) != json_type_object)
        throw std::runtime_error("invalid renderer JSON");
    auto operation = field(root, "op");
    if (json_object_get_type(operation) != json_type_string)
        throw std::runtime_error("invalid renderer operation");
    const std::string op = json_object_get_string(operation);
    if (op != "native_pose" || json_object_object_length(root) != 6)
        throw std::runtime_error("unsupported renderer command");
    BodyPoseMessage input{};
    input.time = number(field(root, "time"));
    input.position_time = number(field(root, "position_time"));
    input.orientation_time = number(field(root, "orientation_time"));
    const auto read = [&](const char *key, auto &values) {
        const auto array = field(root, key);
        if (json_object_get_type(array) != json_type_array ||
            json_object_array_length(array) != values.size())
            throw std::runtime_error("invalid body pose dimensions");
        for (size_t i = 0; i < values.size(); ++i)
            values[i] = number(json_object_array_get_idx(array, i));
    };
    read("position", input.position);
    read("orientation", input.orientation);
    pose = body_pose(input, pose);
}
} // namespace ct::ui
