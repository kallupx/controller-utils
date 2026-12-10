#pragma once
#include "tracked_input.h"
#include "steamvr/protocol.h"

namespace ct {
inline int analog_band(float value) {
    return value >= .5f ? 4 : value >= .45f ? 3 : value >= .1f ? 2 : value > .05f ? 1 : 0;
}
inline bool input_transition(const wire::AppInput &a, const wire::AppInput &b, double now) {
    return a.flags != b.flags || a.buttons != b.buttons ||
           analog_band(a.trigger) != analog_band(b.trigger) ||
           analog_band(a.grip) != analog_band(b.grip) ||
           ((a.buttons & 16u) && (a.pad_x != b.pad_x || a.pad_y != b.pad_y)) ||
           ((a.buttons & 64u) && (a.scroll_x != b.scroll_x || a.scroll_y != b.scroll_y)) ||
           (a.stick_x * a.stick_x + a.stick_y * a.stick_y < .06f * .06f) !=
               (b.stick_x * b.stick_x + b.stick_y * b.stick_y < .06f * .06f) ||
           wire::fresh_input_time(a.pose_time, now) != wire::fresh_input_time(b.pose_time, now);
}
inline void publish_input(TrackedInput &tracked, const wire::AppInput &app_input, double time,
                          int trackpad_sensitivity_percent) {
    vr::DriverPose_t body{};
    body.qWorldFromDriverRotation.w = body.qDriverFromHeadRotation.w = 1;
    body.qRotation = {app_input.orientation[0], app_input.orientation[1], app_input.orientation[2],
                      app_input.orientation[3]};
    std::copy(app_input.position, app_input.position + 3, body.vecPosition);
    body.deviceIsConnected = true;
    body.poseIsValid = bool(app_input.flags & 2u);
    body.result =
        body.poseIsValid ? vr::TrackingResult_Running_OK : vr::TrackingResult_Uninitialized;
    ct::TrackedInputState controls;
    controls.time = app_input.time;
    controls.enabled = bool(app_input.flags & 1u);
    controls.activate = !(app_input.flags & 4u);
    controls.cursor_only = app_input.flags & wire::TouchpadCursor;
    controls.pointer_angle_deg = app_input.pointer_angle_deg;
    controls.trackpad_sensitivity_percent = trackpad_sensitivity_percent;
    controls.trigger = app_input.trigger;
    controls.grip = app_input.grip;
    controls.stick_x = app_input.stick_x;
    controls.stick_y = app_input.stick_y;
    controls.back = app_input.buttons & 1u;
    controls.bumper = app_input.buttons & 2u;
    controls.stick_touch = app_input.buttons & 4u;
    controls.stick_click = app_input.buttons & 8u;
    controls.pad_x = app_input.pad_x;
    controls.pad_y = app_input.pad_y;
    controls.pad_touch = app_input.buttons & 16u;
    controls.pad_click = app_input.buttons & 32u;
    controls.scroll_x = app_input.scroll_x;
    controls.scroll_y = app_input.scroll_y;
    controls.scroll_touch = app_input.buttons & 64u;
    controls.scroll_click = app_input.buttons & 128u;
    tracked.update_validated(body, app_input.pose_time, controls, time);
}
} // namespace ct
