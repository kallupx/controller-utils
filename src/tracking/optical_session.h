#pragma once
#include "session_view.h"
#include "input_gate.h"
#include "resume_tracker.h"
#include "platform/linux/child.h"
#include "steamvr/runtime.h"
#include "steamvr/steam_ui.h"
#include "steamvr/optical_socket.h"

namespace ct {
class OpticalSession final : public TrackingSessionView {
    RuntimeView &runtime;
    std::shared_ptr<ControllerDevice> device;
    TrackingCalibration cal;
    std::function<void(const TrackingCalibration &)> save_calibration;
    StationaryGyroBias gyro_calibration;
    bool restart_anchor = false;
    Settings settings;
    std::optional<BindingResult> bound_input;
    OrientationFilter imu;
    InertialPosition position;
    PoseHistory heads;
    std::optional<Quaternion> alignment;
    std::optional<BodyPoseMessage> last_valid_pose;
    std::unique_ptr<ChildChannel> camera;
    FileDescriptor driver;
    std::string serial;
    ResumeTracker resume;
    InputGateController input;
    double started = 0, fix = 0, notified = 0, sent = 0, lit = 0, last_imu = 0, imu_retry = 0,
           last_rendered_orientation = 0, last_rendered_fix = 0, last_presentation = 0;
    bool closed = false, source_ready = false, trigger_binding = false;
    void send_command(const char *op);
    void observation(json_object *event, double now);

  public:
    OpticalSession(RuntimeView &r, std::shared_ptr<ControllerDevice> d, TrackingCalibration c,
                   const Settings &options, const std::filesystem::path &root,
                   const ChildFactory &children, const SteamUiFactory &ui,
                   std::function<void(const TrackingCalibration &)> save = {},
                   const std::optional<TrackingResume> &saved = {});
    ~OpticalSession() override;
    bool acquired() const override {
        return alignment && fix && !guide.started && !closed;
    }
    std::optional<TrackingResume> checkpoint() const override;
    const TrackingInputState &input_state() const override {
        return input.state();
    }
    void controls(const std::optional<ControllerInput> &report, bool enabled,
                  bool typing) override {
        input.controls(report, enabled, typing);
    }
    void binding_input(const BindingResult &value) override {
        bound_input = value;
    }
    void update_options(const Settings &options) override;
    std::optional<BodyPoseMessage> step(const std::vector<ControllerInput> &reports) override;
    void acquire() override;
    void recenter() override;
    std::optional<ui::Feedback> presentation() override;
    void close() override;
};
} // namespace ct
