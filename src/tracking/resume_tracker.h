#pragma once
#include "session_view.h"
#include "calibration.h"
#include "position.h"

namespace ct {
class ResumeTracker {
    std::optional<TrackingResume> resume;
    std::optional<Vector3> last_up;
    double seen = 0, still_since = 0, motion_since = 0;

  public:
    explicit ResumeTracker(const std::optional<TrackingResume> &saved);
    bool pending() const {
        return resume.has_value();
    }
    bool holding_position() const {
        return resume && !motion_since;
    }
    bool showing(double now, double last_imu, const std::optional<Quaternion> &alignment) const;
    void discard(std::optional<Quaternion> &alignment, InertialPosition &position);
    void expire(double now, std::optional<Quaternion> &alignment, InertialPosition &position);
    void observe_motion(const ControllerReport &report, const OrientationFilter &imu,
                        double last_imu, std::optional<Quaternion> &alignment,
                        InertialPosition &position);
    bool align(double now, double last_imu, const OrientationFilter &imu,
               std::optional<Quaternion> &alignment, InertialPosition &position);
    bool check(double time, const Vector3 &led, const Quaternion &orientation,
               const Vector3 &emitter, std::optional<Quaternion> &alignment,
               InertialPosition &position);
    void confirm() {
        resume.reset();
    }
    std::optional<Vector3> prior(double now, const OrientationFilter &imu,
                                 const std::optional<Quaternion> &alignment,
                                 const InertialPosition &position) const;
    std::optional<BodyPoseMessage> preview(double now, double last_imu,
                                           const OrientationFilter &imu,
                                           const std::optional<Quaternion> &alignment,
                                           const InertialPosition &position) const;
    std::optional<TrackingResume> checkpoint(bool acquired, double now, double fix,
                                             const TrackingCalibration &cal,
                                             const OrientationFilter &imu,
                                             const std::optional<Quaternion> &alignment,
                                             const InertialPosition &position) const;
};
} // namespace ct
