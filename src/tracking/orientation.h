#pragma once
#include "controller/sensor_clock.h"
#include "math.h"
#include <array>
#include <deque>
#include <optional>
#include <string>

namespace ct {
struct BodyCalibration {
    unsigned schema = 1;
    std::string controller_serial;
    std::array<Vector3, 3> body_from_report_rotation{};
    Vector3 gyro_bias_report_rad_s{};
};

Vector3 unit(const Vector3 &value);
Quaternion recenter(const Vector3 &gravity, const RigidPose &head);

void validate_body_geometry(const BodyCalibration &calibration, const Vector3 &emitter);

class OrientationHistory {
  public:
    struct Sample {
        double time;
        Quaternion orientation;
    };
    std::deque<Sample> samples;
    void add(double timestamp, const Quaternion &orientation);
    std::optional<Quaternion> at(double timestamp) const;
};

class OrientationFilter {
  public:
    std::array<Vector3, 3> mount;
    Vector3 bias, emitter;
    SensorClock clock;
    OrientationHistory history;
    std::deque<Vector3> still;
    std::optional<std::pair<double, Vector3>> previous;
    std::optional<Quaternion> orientation;
    std::optional<double> orientation_time;
    OrientationFilter(const BodyCalibration &calibration, const std::string &serial,
                      const Vector3 &emitter);
    Vector3 body_vector(const Vector3 &value) const;
    void sample(const ControllerReport &imu, double received, double frame_offset,
                const std::optional<RigidPose> &head, double gravity_gain = 2.);
};
} // namespace ct
