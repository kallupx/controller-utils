#include "resume_tracker.h"
#include <algorithm>

namespace ct {
ResumeTracker::ResumeTracker(const std::optional<TrackingResume> &saved) : resume(saved) {}

void ResumeTracker::expire(double now, std::optional<Quaternion> &alignment,
                           InertialPosition &position) {
    if (resume && motion_since && now - motion_since > .85)
        discard(alignment, position);
}
bool ResumeTracker::align(double now, double last_imu, const OrientationFilter &imu,
                          std::optional<Quaternion> &alignment, InertialPosition &position) {
    const double t = *imu.orientation_time;
    if (alignment || !showing(now, last_imu, alignment) || now - t < -.02 || now - t > .15)
        return false;
    alignment = multiply(resume->pose.orientation, conjugate(*imu.orientation));
    position.sample(t, {}, 0);
    position.observe(t, resume->pose.position, now);
    return true;
}
std::optional<Vector3> ResumeTracker::prior(double now, const OrientationFilter &imu,
                                            const std::optional<Quaternion> &alignment,
                                            const InertialPosition &position) const {
    if (!resume || (!still_since && !motion_since))
        return {};
    if (motion_since && alignment && imu.orientation)
        if (const auto estimated = position.value(now))
            return add(*estimated, rotate(multiply(*alignment, *imu.orientation), imu.emitter));
    return resume->led;
}
std::optional<BodyPoseMessage> ResumeTracker::preview(double now, double last_imu,
                                                      const OrientationFilter &imu,
                                                      const std::optional<Quaternion> &alignment,
                                                      const InertialPosition &position) const {
    if (!showing(now, last_imu, alignment))
        return {};
    auto result = resume->pose;
    result.position_time = now;
    result.orientation_time = last_imu;
    if (motion_since && alignment && imu.orientation)
        if (const auto estimated = position.value(now)) {
            result.position = *estimated;
            result.orientation = multiply(*alignment, *imu.orientation);
        }
    return result;
}
bool ResumeTracker::check(double time, const Vector3 &led, const Quaternion &orientation,
                          const Vector3 &emitter, std::optional<Quaternion> &alignment,
                          InertialPosition &position) {
    if (!position.observations.empty() && time <= position.observations.back().time)
        return false;
    auto expected = resume->led;
    const auto predicted = position.at(time);
    const bool moving = motion_since && time >= motion_since - .02;
    if (moving && predicted && alignment)
        expected = add(predicted->position, rotate(multiply(*alignment, orientation), emitter));
    if (distance(led, expected) > (moving ? .22 : .15)) {
        discard(alignment, position);
        return false;
    }
    if (!alignment && !still_since)
        return false;
    if (seen && time > seen && time - seen <= .15) {
        if (!alignment)
            alignment = multiply(resume->pose.orientation, conjugate(orientation));
        return true;
    }
    seen = time;
    return false;
}
void ResumeTracker::discard(std::optional<Quaternion> &alignment, InertialPosition &position) {
    if (!resume)
        return;
    resume.reset();
    alignment.reset();
    position = InertialPosition(position.smoothing);
}
void ResumeTracker::observe_motion(const ControllerReport &report, const OrientationFilter &imu,
                                   double last_imu, std::optional<Quaternion> &alignment,
                                   InertialPosition &position) {
    const auto acceleration = imu.body_vector(report.acceleration);
    const double gravity = norm(acceleration);
    const double angular = norm(subtract(report.angular_velocity, imu.bias));
    const bool quiet = angular < .15 && std::abs(gravity - 9.80665) < .8;
    if (quiet)
        last_up = scale(acceleration, 1 / gravity);
    if (!resume)
        return;
    const bool tilted = quiet && dot(*last_up, resume->up) < .94;
    if (alignment) {
        if (!motion_since && (tilted || angular > .3 || std::abs(gravity - 9.80665) > .8))
            motion_since = last_imu;
    } else if (angular > .65 || tilted || (still_since && std::abs(gravity - 9.80665) > 1.8)) {
        discard(alignment, position);
    } else if (!quiet) {
        still_since = 0;
        seen = 0;
    } else if (!still_since) {
        still_since = last_imu;
    }
}
bool ResumeTracker::showing(double now, double last_imu,
                            const std::optional<Quaternion> &alignment) const {
    return resume && now - last_imu < .15 &&
           (alignment || (still_since && last_imu - still_since >= .12));
}
std::optional<TrackingResume> ResumeTracker::checkpoint(bool acquired, double now, double fix,
                                                        const TrackingCalibration &cal,
                                                        const OrientationFilter &imu,
                                                        const std::optional<Quaternion> &alignment,
                                                        const InertialPosition &position) const {
    if (resume)
        return motion_since ? std::nullopt : resume;
    if (!acquired || !imu.orientation || !imu.orientation_time)
        return {};
    const auto estimated = position.value(now);
    if (!estimated)
        return {};
    const auto orientation = multiply(*alignment, *imu.orientation);
    const auto up = last_up.value_or(rotate(conjugate(orientation), {0, 1, 0}));
    const auto led = add(*estimated, rotate(orientation, cal.emitter));
    return TrackingResume{cal.headset_serial,
                          cal.body.controller_serial,
                          led,
                          up,
                          {fix, now, *estimated, *imu.orientation_time, orientation}};
}
} // namespace ct
