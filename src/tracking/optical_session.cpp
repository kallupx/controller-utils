#include "optical_session.h"
#include "platform/linux/resource.h"
#include <algorithm>
#include <iostream>

namespace ct {
namespace {
double optical_smoothing(const Settings &settings) {
    return settings.smoothing_ms / 500.;
}
} // namespace
OpticalSession::OpticalSession(RuntimeView &r, std::shared_ptr<ControllerDevice> d,
                               TrackingCalibration c, const Settings &options,
                               const std::filesystem::path &root, const ChildFactory &children,
                               const SteamUiFactory &ui,
                               std::function<void(const TrackingCalibration &)> save,
                               const std::optional<TrackingResume> &saved)
    : runtime(r), device(std::move(d)), cal(std::move(c)), save_calibration(std::move(save)),
      settings(options), imu(cal.body, device->serial(), cal.emitter),
      position(optical_smoothing(options)), serial(device->serial()),
      resume(saved && saved->headset_serial == cal.headset_serial &&
                     saved->controller_serial == serial
                 ? saved
                 : std::nullopt),
      input(runtime, *device, serial) {
    update_options(options);
    started = last_imu = raw_time();
    status = "Waiting for Frame's tracking cameras.";
    if (runtime.serial(0) != cal.headset_serial || !runtime.head_pose())
        throw std::runtime_error("Put the calibrated Frame on to start tracking.");
    try {
        driver.reset(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        sockaddr_un a{};
        auto size = optical::address(a);
        if (!driver || connect(driver.get(), reinterpret_cast<sockaddr *>(&a), size) ||
            !optical::same_user(driver.get()))
            throw std::runtime_error(
                "Controller Utils optical driver is unavailable. Restart SteamVR.");
        camera =
            children({"/usr/bin/python3", "-B", (root / "optical/frame_camera_runtime.py").string(),
                      cal.headset_serial});
        input.open(ui);
    } catch (...) {
        close();
        throw;
    }
}
OpticalSession::~OpticalSession() {
    try {
        close();
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
    }
}
void OpticalSession::send_command(const char *op) {
    json::Value msg(json_object_new_object());
    json::set(msg.get(), "op", op);
    json::set(msg.get(), "time", raw_time());
    camera->send(msg.get());
}
void OpticalSession::acquire() {
    resume.discard(alignment, position);
    restart_anchor = false;
    send_command("reacquire");
    guide.begin(raw_time());
}
void OpticalSession::recenter() {
    const auto head = runtime.head_pose(2);
    if (resume.pending() || !alignment || !imu.orientation || !head) {
        acquire();
        return;
    }
    const auto back = rotate(multiply(*alignment, *imu.orientation), {0, 0, 1});
    if (std::min(std::hypot((*head)[2], (*head)[10]), std::hypot(back[0], back[2])) < .25)
        return;
    const double half = (std::atan2((*head)[2], (*head)[10]) - std::atan2(back[0], back[2])) / 2;
    alignment = multiply(Quaternion{std::cos(half), 0, std::sin(half), 0}, *alignment);
    if (!guide.started)
        guide.finish(raw_time());
}
void OpticalSession::update_options(const Settings &options) {
    if (lit && options.brightness != settings.brightness)
        device->enable_ir(options.brightness);
    settings = options;
    position.smoothing = optical_smoothing(options);
    const auto &select = settings.bindings[BindingAction::Select];
    trigger_binding = std::find(select.begin(), select.end(), 0x800000) != select.end();
}
void OpticalSession::observation(json_object *event, double now) {
    auto op = json::string(json::field(event, "op"));
    if (op == "error")
        throw std::runtime_error(json::string(json::field(event, "message")));
    if (op == "disconnected")
        throw CameraDisconnected();
    if (op == "waiting" && !source_ready) {
        status = json::string(json::field(event, "message"));
        return;
    }
    if (op == "ready") {
        if (source_ready)
            return;
        device->enable_imu();
        device->enable_ir(0);
        send_command("dark");
        if (resume.pending())
            send_command("check_resume");
        last_imu = raw_time();
        source_ready = true;
        return;
    }
    if (op == "light") {
        if (!source_ready) {
            send_command("request_ready");
            return;
        }
        device->enable_ir(settings.brightness);
        lit = now;
        send_command("lit");
        return;
    }
    if (op != "seed" && op != "led" && op != "bearing")
        throw std::runtime_error("Unknown camera observation");
    const double t = json::number(json::field(event, "time"));
    if (op == "seed" && fix && !guide.started)
        return;
    if (guide.started && t < *guide.started)
        return;
    const auto head = heads.interpolate_at(t);
    if ((op != "seed" && t <= fix) || now - t < -.02 || now - t > (op == "seed" ? .55 : .15) ||
        !head || !imu.clock.scale) {
        if (op == "seed")
            acquire();
        return;
    }
    Vector3 point;
    auto measured = imu.history.at(t);
    if (op == "seed") {
        const auto pose = json::numbers<12>(json::field(event, "transform"));
        const auto rotation = quaternion(pose);
        point = translation(pose);
        if (!finite(point) || norm(point) > 1.6) {
            acquire();
            return;
        }
        const auto world = multiply(head->orientation, rotation);
        if (!measured) {
            if (imu.orientation) {
                acquire();
                return;
            }
            imu.orientation = world;
            imu.orientation_time = t;
            measured = world;
        }
        resume.discard(alignment, position);
        alignment = multiply(world, conjugate(*measured));
        restart_anchor = bool(guide.started);
        if (!restart_anchor)
            guide.finish(now);
    } else if (op == "led")
        point = json::numbers<3>(json::field(event, "point"));
    if (!measured || t <= fix || now - t > .15)
        return;
    if (op == "bearing") {
        if (!alignment || !fix)
            return;
        const auto emitter = rotate(multiply(*alignment, *measured), cal.emitter);
        const auto origin = json::numbers<3>(json::field(event, "origin"));
        const auto ray = json::numbers<3>(json::field(event, "direction"));
        if (finite(origin) && norm(origin) < .5 && std::abs(norm(ray) - 1) < .001)
            position.correct_bearing(t, add(head->position, rotate(head->orientation, origin)),
                                     rotate(head->orientation, unit(ray)), emitter, now);
        return;
    }
    if (!finite(point) || norm(point) > 1.6)
        return;
    const auto led = add(head->position, rotate(head->orientation, point));
    const bool confirming_resume = resume.pending() && op == "led";
    if (confirming_resume && !resume.check(t, led, *measured, cal.emitter, alignment, position))
        return;
    if (!alignment)
        return;
    const auto emitter = rotate(multiply(*alignment, *measured), cal.emitter);
    const auto world = subtract(led, emitter);
    if (restart_anchor) {
        const auto estimate = position.at(t);
        const auto current = position.value(now);
        if (current && distance(estimate ? estimate->position : *current, world) > 1.5)
            position = InertialPosition(position.smoothing);
    }
    if (!position.time)
        position.sample(std::max(t, imu.orientation_time.value_or(t)), {}, 0);
    if (position.observe(t, world, now)) {
        fix = t;
        if (confirming_resume) {
            send_command("resume");
            resume.confirm();
        }
        if (restart_anchor) {
            restart_anchor = false;
            guide.finish(now);
        }
    }
}
std::optional<TrackingResume> OpticalSession::checkpoint() const {
    return resume.checkpoint(acquired(), raw_time(), fix, cal, imu, alignment, position);
}
std::optional<BodyPoseMessage> OpticalSession::step(const std::vector<ControllerInput> &reports) {
    const double now = raw_time(), mono = monotonic_time();
    const auto head = runtime.head_pose(2);
    if (!head)
        throw std::runtime_error("Headset asleep. Tracking will resume when worn.");
    heads.add(now, head);
    resume.expire(now, alignment, position);
    for (const auto &r : reports) {
        if (!source_ready)
            break;
        const auto old = imu.orientation_time;
        const auto tick = imu.clock.last_tick;
        // During a swing the accelerometer is a poor gravity reference for the gyro.
        const double gravity_gain = !alignment || position.stationary ? 2. : .4;
        imu.sample(r.report, r.received, now - mono, head, gravity_gain);
        if (imu.clock.last_tick != tick) {
            last_imu = r.received + now - mono;
            resume.observe_motion(r.report, imu, last_imu, alignment, position);
            if (!cal.gyro_calibrated) {
                if (fix && !position.stationary)
                    gyro_calibration = {};
                else if (const auto bias = gyro_calibration.sample(r.report, r.received)) {
                    cal.body.gyro_bias_report_rad_s = imu.bias = *bias;
                    cal.gyro_calibrated = true;
                    if (imu.previous)
                        imu.previous->second =
                            imu.body_vector(subtract(r.report.angular_velocity, *bias));
                    try {
                        if (save_calibration)
                            save_calibration(cal);
                    } catch (const std::exception &error) {
                        std::cerr << "Could not save controller gyro bias: " << error.what()
                                  << '\n';
                    }
                }
            }
        }
        if (!imu.orientation_time || old == imu.orientation_time)
            continue;
        const double t = *imu.orientation_time;
        if (resume.align(now, last_imu, imu, alignment, position))
            continue;
        if (alignment && imu.orientation && (!position.time || t > *position.time)) {
            if (resume.holding_position())
                position.sample(t, {}, 0);
            else {
                const auto acc = rotate(*imu.orientation, imu.body_vector(r.report.acceleration));
                // Remove gravity before applying the palm alignment's estimated tilt.
                position.sample(t, rotate(*alignment, subtract(acc, {0, 9.80665, 0})),
                                norm(r.report.angular_velocity));
            }
        }
    }
    const auto worker_exit = camera->exit_status();
    for (const auto &event : camera->poll())
        observation(event.get(), raw_time());
    if (worker_exit)
        throw std::runtime_error("Camera worker stopped.");
    if (source_ready && now - notified >= .015) {
        json::Value msg(json_object_new_object());
        json::set(msg.get(), "op", "sample");
        json::set(msg.get(), "time", now);
        const auto relative_to_head = [&](const Vector3 &point) {
            return rotate(conjugate(heads.samples.back().orientation),
                          subtract(point, translation(*head)));
        };
        if (const auto led = resume.prior(now, imu, alignment, position)) {
            const auto prior = relative_to_head(*led);
            json::set(msg.get(), "prior", json::Value(json::value(prior)));
        } else if (alignment && imu.orientation && imu.orientation_time &&
                   wire::fresh_input_time(*imu.orientation_time, now) &&
                   now - *imu.orientation_time < .06 && fix && now - fix < .8) {
            if (const auto p = position.value(now)) {
                const auto emitter = rotate(multiply(*alignment, *imu.orientation), cal.emitter);
                const auto prior = relative_to_head(add(*p, emitter));
                json::set(msg.get(), "prior", json::Value(json::value(prior)));
            }
        }
        if ((!alignment || resume.pending() || guide.started) && !reports.empty()) {
            const auto &r = reports.back().report;
            const auto a = imu.body_vector(r.acceleration);
            const double gravity = norm(a);
            if (gravity > 8.8 && gravity < 10.8 && norm(r.angular_velocity) < 1.5) {
                const auto up = scale(a, 1 / gravity);
                json_object *arr = json_object_new_array();
                json_object_array_add(arr,
                                      json::value(Vector3{(*head)[4], (*head)[5], (*head)[6]}));
                json_object_array_add(arr, json::value(up));
                json::set(msg.get(), "up", json::Value(arr));
            }
        }
        camera->send(msg.get());
        notified = now;
    }
    if (source_ready && now - last_imu > .08) {
        if (now - last_imu > 5)
            throw std::runtime_error("Controller IMU stopped.");
        if (!reports.empty() && mono - reports.back().received < .15 && now >= imu_retry) {
            device->resume_imu();
            imu_retry = now + .5;
        }
    }
    if (bound_input) {
        const auto actions = std::exchange(bound_input->fired, {});
        if (actions[binding_index(BindingAction::Restart)])
            acquire();
        else if (actions[binding_index(BindingAction::Realign)])
            recenter();
    }
    std::optional<BodyPoseMessage> result;
    if (alignment && imu.orientation && imu.orientation_time &&
        wire::fresh_input_time(*imu.orientation_time, now) && fix &&
        fix <= *imu.orientation_time + .02) {
        auto p = position.value(now);
        if (p)
            result = BodyPoseMessage{fix, now, *p, *imu.orientation_time,
                                     multiply(*alignment, *imu.orientation)};
    }
    if (result)
        last_valid_pose = result;
    else if (last_valid_pose && wire::fresh_input_time(last_valid_pose->orientation_time, now))
        result = last_valid_pose;
    const bool publish = now - sent >= .009;
    const bool cursor_only = input.update(result.has_value(), mono, publish);
    if (publish) {
        auto controls = input.virtual_controls();
        if (bound_input) {
            // Both the native gate and Bluetooth menu transport feed this same virtual
            // pointer. Leave axes and pad contacts intact, remap only the digital actions.
            const auto click = bound_input->held[binding_index(BindingAction::Select)];
            const auto secondary = bound_input->held[binding_index(BindingAction::Secondary)];
            controls.trigger =
                click ? (bound_input->click & 0x800000 ? std::max(.5, controls.trigger) : 1.)
                      : (trigger_binding && controls.trigger < .45 ? controls.trigger : 0.);
            controls.grip =
                secondary ? (bound_input->secondary & 0x8000000 ? std::max(.5, controls.grip) : 1.)
                          : 0.;
            controls.back = bound_input->held[binding_index(BindingAction::Back)];
            controls.bumper = controls.stick_click = controls.pad_click = controls.scroll_click =
                false;
        }
        auto driver_pose = result;
        if (driver_pose)
            driver_pose->time = driver_pose->orientation_time;
        optical::Packet packet{};
        if (serial.size() >= sizeof(packet.serial))
            throw std::runtime_error("Invalid controller serial");
        serial.copy(packet.serial, serial.size());
        packet.input = bridge_input(started, now, driver_pose, controls, input.active(),
                                    settings.pointer_angle_deg);
        if (cursor_only)
            packet.input.flags |= wire::TouchpadCursor;
        packet.trackpad_sensitivity_percent = settings.trackpad_sensitivity_percent;
        // Keep the default cursor compatible with a driver that only reads version 2.
        if (packet.trackpad_sensitivity_percent == DefaultTrackpadSensitivity)
            packet.version = optical::Packet::PointerAngleVersion;
        const ssize_t n = send(driver.get(), &packet, packet.size(), MSG_NOSIGNAL);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            throw std::runtime_error("Optical driver disconnected.");
        sent = now;
    }
    if (!result)
        result = resume.preview(now, last_imu, imu, alignment, position);
    if (!source_ready)
        return {};
    if (resume.pending() && result)
        status = "Showing the last known gamepad position.";
    else
        status = result
                     ? (now - fix > .15 ? "Using motion sensors between stereo LED fixes."
                                        : "Tracking with Frame cameras and gamepad motion sensors.")
                     : (lit ? (resume.pending() ? "Looking for the gamepad where it was left."
                                                : "Looking for the gamepad and your hands.")
                            : "Starting Frame cameras.");
    if (!result || result->orientation_time <= last_rendered_orientation ||
        result->time < last_rendered_fix)
        return {};
    last_rendered_orientation = result->orientation_time;
    last_rendered_fix = result->time;
    return result;
}
json::Value OpticalSession::presentation() {
    const double now = raw_time();
    if (now - last_presentation < .05)
        return {};
    last_presentation = now;
    if (bound_input && bound_input->restart)
        return tracking_feedback(now, "restart",
                                 bound_input->restart_on_release
                                     ? "Hold, then release to restart tracking."
                                     : "Keep holding to restart tracking.",
                                 bound_input->restart);
    if (bound_input && bound_input->realign)
        return tracking_feedback(now, "realign",
                                 "Point the gamepad where you are looking. Hold, then release.",
                                 bound_input->realign);
    if (lit && guide.started)
        return tracking_feedback(now, "palm",
                                 "Restarting tracking. Hold the gamepad normally where the "
                                 "cameras can see it.");
    if (!fix && !resume.showing(now, last_imu, alignment))
        return tracking_feedback(now, lit && !resume.pending() ? "palm" : "connecting", status);
    if (guide.completed && now - *guide.completed < 2)
        return tracking_feedback(now, "ready", "Gamepad aligned.", 1);
    json::Value feedback(json_object_new_object());
    json::set(feedback.get(), "op", "tracking_feedback");
    json::set(feedback.get(), "active", false);
    return feedback;
}
void OpticalSession::close() {
    if (closed)
        return;
    closed = true;
    input.disconnect();
    driver.reset();
    std::exception_ptr failure;
    try {
        if (camera)
            camera->close("{\"op\":\"stop\"}\n", 10);
    } catch (...) {
        failure = std::current_exception();
    }
    try {
        input.close();
    } catch (...) {
        failure = std::current_exception();
    }
    try {
        device->restore();
    } catch (...) {
        failure = std::current_exception();
    }
    if (failure)
        std::rethrow_exception(failure);
}
} // namespace ct
