#include "application.h"
#include "platform/linux/error.h"
#include "platform/linux/resource.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <system_error>

namespace ct {
namespace {
void put(json_object *value, const char *name, bool flag) {
    json_object_object_add(value, name, json_object_new_boolean(flag));
}
void put(json_object *value, const char *name, const std::string &text) {
    json_object_object_add(value, name, json_object_new_string(text.c_str()));
}
json::Value message(const char *op) {
    json::Value value(json_object_new_object());
    put(value.get(), "op", std::string(op));
    return value;
}
void exact_fields(json_object *event, std::initializer_list<const char *> names,
                  const char *error) {
    if (json_object_object_length(event) != int(names.size()))
        throw std::invalid_argument(error);
    for (const auto name : names) {
        json_object *field = nullptr;
        if (!json_object_object_get_ex(event, name, &field))
            throw std::invalid_argument(error);
    }
}
std::string ui_text(std::string text, size_t limit) {
    std::replace(text.begin(), text.end(), ';', '.');
    for (size_t at = 0; (at = text.find("\xe2\x80\x94", at)) != std::string::npos;)
        text.replace(at, 3, ",");
    size_t characters = 0, end = 0;
    while (end < text.size()) {
        if ((uint8_t(text[end]) & 0xc0) != 0x80 && characters++ == limit)
            break;
        ++end;
    }
    text.resize(end);
    return text;
}
json::Value controls_message(const ControllerInput &input, double offset) {
    auto value = message("controls");
    const auto &r = input.report;
    json_object_object_add(value.get(), "time", json_object_new_double(input.received + offset));
    json_object_object_add(value.get(), "buttons", json_object_new_int64(r.buttons));
    json_object_object_add(value.get(), "triggers", json::value(r.triggers));
    json_object_object_add(value.get(), "left_pad", json::value(r.left_pad));
    json_object_object_add(value.get(), "right_pad", json::value(r.right_pad));
    json_object_object_add(value.get(), "left_stick", json::value(r.left_stick));
    json_object_object_add(value.get(), "right_stick", json::value(r.right_stick));
    return value;
}
json::Value pose_message(const BodyPoseMessage &pose) {
    auto value = message("native_pose");
    json_object_object_add(value.get(), "time", json_object_new_double(pose.time));
    json_object_object_add(value.get(), "position_time",
                           json_object_new_double(pose.position_time));
    json_object_object_add(value.get(), "position", json::value(pose.position));
    json_object_object_add(value.get(), "orientation_time",
                           json_object_new_double(pose.orientation_time));
    json_object_object_add(value.get(), "orientation", json::value(pose.orientation));
    return value;
}
bool shortcut_failure(const std::exception &error) {
    return dynamic_cast<const std::runtime_error *>(&error) != nullptr;
}
} // namespace

bool retryable(const std::exception &error) {
    if (dynamic_cast<const ConnectionError *>(&error) ||
        dynamic_cast<const TimeoutError *>(&error) ||
        dynamic_cast<const std::system_error *>(&error))
        return true;
    const std::string text(error.what());
    for (const auto prefix : {"Headset asleep", "Put the Frame on", "connect one Steam Controller",
                              "Put Frame on", "Camera worker stopped", "Controller IMU stopped",
                              "sensor clock reset or long input gap"})
        if (text.rfind(prefix, 0) == 0)
            return true;
    return false;
}

Application::Application(ApplicationHost &host, const Settings &options, bool background,
                         std::function<double()> monotonic, std::function<double()> raw)
    : host_(host), options_(options), monotonic_(monotonic ? std::move(monotonic) : monotonic_time),
      raw_(raw ? std::move(raw) : raw_time),
      status_(options.tracking_enabled ? "Waiting for controller" : "Tracking off"),
      show_settings_(!background) {
    host_.autostart(options_.autostart);
    host_.save(options_);
}
Application::~Application() {
    try {
        close();
    } catch (const std::exception &error) {
        std::cerr << "Controller Utils shutdown: " << error.what() << '\n';
    }
}
void Application::send_op(const char *op) {
    host_.send(message(op));
}
void Application::close_session() {
    auto closing = std::move(session_);
    if (closing)
        closing->close();
}
void Application::close() {
    running_ = false;
    close_session();
}

bool Application::action(json_object *event) {
    const auto name = json::string(json::field(event, "action"));
    if (name == "quit")
        running_ = false;
    else if (name == "toggle") {
        options_.tracking_enabled = !options_.tracking_enabled;
        host_.save(options_);
        retry_ = 0;
    } else if (name == "autostart") {
        host_.autostart(!options_.autostart);
        options_.autostart = !options_.autostart;
        host_.save(options_);
    } else if (name == "automatic_updates") {
        options_.automatic_updates = !options_.automatic_updates;
        host_.save(options_);
    } else if (name == "check_updates" || name == "apply_update") {
        host_.update(name == "apply_update");
    } else if (name == "debug_logging" || name == "save_debug_log") {
        host_.debug_action(name == "save_debug_log");
    } else if (name == "input_toggle")
        send_op("input_toggle");
    else if (name == "pinned") {
        options_.pinned = !options_.pinned;
        host_.save(options_);
    } else if (name == "steam_shortcuts") {
        const auto values = options_.effective_bindings();
        const auto &toggle = values[BindingAction::Toggle];
        if (std::any_of(toggle.begin(), toggle.end(),
                        [](uint32_t buttons) { return buttons & SteamButton; }))
            input_status_ =
                std::string("Choose a different pointer button before enabling Steam shortcuts.");
        else {
            input_status_.reset();
            options_.steam_shortcuts = !options_.steam_shortcuts;
        }
        host_.save(options_);
    } else if (name == "recenter" && session_) {
        session_->recenter();
        send_op("hide");
    } else if (name == "acquire" && options_.tracking_enabled) {
        send_op("hide");
        return true;
    } else if (name == "brightness_down" || name == "brightness_up" || name == "smoothing_down" ||
               name == "smoothing_up") {
        const bool brightness = name.rfind("brightness", 0) == 0;
        auto &value = brightness ? options_.brightness : options_.smoothing_ms;
        value = std::clamp(value + (name.find("_up") != std::string::npos ? 10 : -10), 0,
                           brightness ? 100 : 150);
        host_.save(options_);
        if (session_)
            session_->update_options(options_);
    }
    return false;
}

void Application::save_bindings(const Bindings &values) {
    auto next = options_;
    next.set_bindings(values);
    host_.save(next);
    options_ = next;
    if (session_)
        session_->update_options(options_);
    bindings_.reset();
    last_status_ = 0;
}

void Application::apply_binding(uint32_t buttons) {
    if (!valid_binding(capture_action_, buttons)) {
        binding_message_ = "Reserved button. Choose a different binding.";
        return;
    }
    auto values = options_.effective_bindings();
    if (const auto conflict = values.conflict(capture_action_, capture_slot_, buttons)) {
        binding_message_ = std::string("Already bound to ") +
                           BindingDefinitions[binding_index(*conflict)].label + ".";
        return;
    }
    values[capture_action_][capture_slot_] = buttons;
    save_bindings(values);
    binding_message_.clear();
}

void Application::edit_binding(json_object *event) {
    const auto kind = json::string(json::field(event, "kind"));
    if (kind == "activation")
        exact_fields(event, {"op", "kind", "action", "slot", "mode"},
                     "Invalid binding activation.");
    else
        exact_fields(event, {"op", "kind", "action", "slot"}, "Invalid binding edit.");
    const auto action = binding_action(json::string(json::field(event, "action")));
    const auto slot = json::integer(json::field(event, "slot"));
    capture_.reset();
    binding_message_.clear();
    last_status_ = 0;
    if (kind == "cancel")
        return;
    if (kind == "reset_all") {
        save_bindings({});
        return;
    }
    if (!action || slot < 0 || slot >= int64_t(BindingSlots))
        throw std::invalid_argument("Invalid binding edit.");
    capture_action_ = *action;
    capture_slot_ = size_t(slot);
    if (kind == "capture") {
        capture_.emplace(monotonic_());
        bindings_.reset();
    } else if (kind == "clear") {
        apply_binding(0);
    } else if (kind == "activation") {
        const auto mode = binding_mode(json::string(json::field(event, "mode")));
        auto values = options_.effective_bindings();
        if (!mode || !values.set_mode(*action, capture_slot_, *mode))
            throw std::invalid_argument("Invalid binding activation.");
        if (const auto conflict =
                values.conflict(*action, capture_slot_, values[*action][capture_slot_])) {
            binding_message_ = std::string("Already bound to ") +
                               BindingDefinitions[binding_index(*conflict)].label +
                               " with this activation.";
            return;
        }
        if (values != options_.effective_bindings())
            save_bindings(values);
    } else if (kind == "reset") {
        auto values = options_.effective_bindings();
        values.reset_action(*action);
        for (size_t i = 0; i < BindingSlots; ++i)
            if (const auto conflict = values.conflict(*action, i, values[*action][i])) {
                binding_message_ = std::string("Clear the binding for ") +
                                   BindingDefinitions[binding_index(*conflict)].label + " first.";
                return;
            }
        save_bindings(values);
    } else
        throw std::invalid_argument("Unknown binding edit.");
}

uint32_t Application::input_buttons(const ControllerReport &report) {
    uint32_t pressed = 0;
    const auto add = [&](uint32_t button, bool contact, double pressure, double down, double up) {
        if (contact && pressure >= (analog_buttons_ & button ? up : down))
            pressed |= button;
    };
    add(0x800000, true, report.triggers[1], .5, .45);
    add(0x8000000, true, report.triggers[0], .5, .45);
    add(0x400000, report.buttons & 0x00200000, report.right_pad[2], .12, .075);
    add(0x4000000, report.buttons & 0x02000000, report.left_pad[2], .12, .075);
    analog_buttons_ = pressed;
    return report.buttons | pressed;
}

void Application::step(bool awake, bool connected, const std::vector<ControllerInput> &reports) {
    if (!running_)
        return;
    if (reports.size() > 256)
        throw std::invalid_argument("controller report batch exceeded limit");
    if (connected != was_connected_) {
        latest_input_.reset();
        tracking_problem_.reset();
        retry_ = last_status_ = 0;
        was_connected_ = connected;
    }
    const auto sample = reports.empty() ? std::optional<ControllerInput>() : reports.back();
    const bool in_dashboard = awake && host_.dashboard_input();
    const bool local_input = awake && connected && (in_dashboard || host_.local_input());
    auto events = host_.events();
    // A close/focus loss or a click starting capture takes precedence over this report batch.
    for (auto &event : events) {
        const auto op = json::find(event.get(), "op");
        if (op && json::string(op) == "binding_edit") {
            if (in_dashboard)
                edit_binding(event.get());
            event.reset();
        }
    }
    if ((!in_dashboard || !connected) && capture_) {
        capture_.reset();
        bindings_.reset();
        last_status_ = 0;
    }
    if (!in_dashboard && ui_enabled_) {
        send_op("input_off");
        ui_enabled_ = false;
    }
    if (!local_input)
        analog_buttons_ = latest_buttons_ = 0;
    if (local_input != previous_local_input_) {
        bindings_.reset();
        previous_local_input_ = local_input;
    }
    auto values = options_.effective_bindings();
    if (!in_dashboard) {
        // Only the reserved Steam chords run outside the local dashboard. A flat
        // Remote Play session can own input even when SteamVR has no scene PID.
        for (size_t i = 0; i < BindingCount; ++i)
            for (auto &mask : values.rows[i])
                if (!(mask & SteamButton) && (i >= binding_index(BindingAction::Keyboard) ||
                                              i == binding_index(BindingAction::Toggle)))
                    mask = 0;
    }
    const bool reserved_toggle =
        std::any_of(values[BindingAction::Toggle].begin(), values[BindingAction::Toggle].end(),
                    [](uint32_t mask) { return mask & SteamButton; });
    const bool system_requested =
        local_input && !reserved_toggle &&
        (values.uses(SteamButton) || values[BindingAction::Dashboard] != BindingSlotsForAction{});
    bool allow = false;
    try {
        allow = host_.system_input(system_requested);
        if (allow || !system_requested)
            system_status_.reset();
    } catch (const std::exception &error) {
        if (!shortcut_failure(error))
            throw;
        const auto message = "Steam shortcuts unavailable: " + std::string(error.what());
        if (system_status_ != message)
            host_.log(message);
        system_status_ = message;
    }
    const bool camera_available = !options_.tracking_enabled || (session_ && session_->acquired());
    BindingActions eligible;
    const auto enable = [&](BindingAction action, bool enabled) {
        eligible.set(binding_index(action), local_input && enabled);
    };
    enable(BindingAction::Toggle, in_dashboard && !keyboard_.typing);
    enable(BindingAction::Realign, in_dashboard && options_.tracking_enabled);
    enable(BindingAction::Restart, in_dashboard && options_.tracking_enabled);
    for (auto action : {BindingAction::Select, BindingAction::Secondary, BindingAction::Back})
        enable(action, ui_enabled_ && !keyboard_.typing);
    enable(BindingAction::Dashboard, allow);
    enable(BindingAction::Keyboard, allow);
    for (auto action : {BindingAction::Recenter, BindingAction::Passthrough,
                        BindingAction::Screenshot, BindingAction::Camera})
        enable(action, allow && options_.steam_shortcuts &&
                           (action != BindingAction::Camera || camera_available));

    routed_ = {};
    BindingActions fired;
    const auto read = [&](std::optional<uint32_t> buttons, double time, bool fresh) {
        if (capture_) {
            if (const auto captured = capture_->update(buttons, time)) {
                if (*captured)
                    apply_binding(*captured);
                else
                    binding_message_ = "No buttons captured.";
                capture_.reset();
                bindings_.reset();
                bindings_.update(options_.effective_bindings(), eligible, latest_buttons_, time,
                                 local_input && fresh, options_.hold_timings());
                last_status_ = 0;
            }
            return;
        }
        routed_ = bindings_.update(values, eligible, latest_buttons_, time, local_input && fresh,
                                   options_.hold_timings());
        fired |= routed_.fired;
    };
    const bool began_in_capture = bool(capture_);
    for (const auto &report : reports) {
        latest_buttons_ = input_buttons(report.report);
        if (!began_in_capture || capture_)
            read(latest_buttons_, report.received, true);
    }
    if (reports.empty()) {
        const auto now = monotonic_();
        const bool fresh = latest_input_ && now - latest_input_->received >= -.02 &&
                           now - latest_input_->received <= .15;
        read(std::nullopt, now, fresh);
    }
    const auto fired_action = [&](BindingAction action) { return fired[binding_index(action)]; };
    if (fired_action(BindingAction::Toggle))
        send_op("input_toggle");
    if (sample) {
        latest_input_ = sample;
        host_.send(controls_message(*sample, raw_() - monotonic_()));
    }
    const bool camera_requested = fired_action(BindingAction::Camera);
    for (auto action : {BindingAction::Dashboard, BindingAction::Keyboard, BindingAction::Recenter,
                        BindingAction::Passthrough, BindingAction::Screenshot}) {
        if (!fired_action(action))
            continue;
        const bool keyboard = action == BindingAction::Keyboard;
        auto &feature_status = keyboard ? keyboard_status_ : shortcut_status_;
        try {
            if (keyboard)
                host_.request_keyboard();
            else
                host_.shortcut(BindingDefinitions[binding_index(action)].key);
            feature_status.reset();
        } catch (const std::exception &error) {
            if (!shortcut_failure(error))
                throw;
            feature_status = error.what();
            host_.log(*feature_status);
        }
    }
    if (!shortcut_animation_error_) {
        try {
            host_.shortcut_progress(routed_.recenter);
        } catch (const std::exception &error) {
            if (!shortcut_failure(error))
                throw;
            shortcut_animation_error_ = true;
            animation_status_ = "Shortcut animation unavailable: " + std::string(error.what());
            host_.log(*animation_status_);
        }
    }
    if (auto error = host_.keyboard_error()) {
        keyboard_status_ = *error;
        host_.log(*error);
    }
    if (show_settings_) {
        send_op("show_settings");
        show_settings_ = false;
    }
    const bool restart_shortcut = fired_action(BindingAction::Restart);
    bool restart = false;
    for (auto &event : events) {
        if (!event)
            continue;
        const auto op = json::find(event.get(), "op");
        if (!op)
            continue;
        const auto name = json::string(op);
        if (name == "keyboard_state") {
            exact_fields(event.get(), {"op", "time", "visible", "gaze_valid", "gaze_on_keyboard"},
                         "Invalid native keyboard observation.");
            keyboard_.observe({json::number(json::field(event.get(), "time")),
                               json::boolean(json::field(event.get(), "visible")),
                               json::boolean(json::field(event.get(), "gaze_valid")),
                               json::boolean(json::field(event.get(), "gaze_on_keyboard"))},
                              raw_());
        } else if (name == "pointer_enabled") {
            exact_fields(event.get(), {"op", "enabled"}, "invalid pointer activation event");
            ui_enabled_ = json::boolean(json::field(event.get(), "enabled")) && in_dashboard;
        } else if (name == "pointer_angle") {
            exact_fields(event.get(), {"op", "degrees"}, "invalid pointer angle event");
            const auto degrees = json::integer(json::field(event.get(), "degrees"));
            if (!valid_pointer_angle(degrees))
                throw std::invalid_argument("invalid pointer angle");
            if (degrees != options_.pointer_angle_deg) {
                auto next = options_;
                next.pointer_angle_deg = int(degrees);
                host_.save(next);
                options_ = next;
                if (session_)
                    session_->update_options(options_);
                last_status_ = 0;
            }
        } else if (name == "trackpad_sensitivity") {
            exact_fields(event.get(), {"op", "percent"}, "invalid trackpad sensitivity event");
            const auto percent = json::integer(json::field(event.get(), "percent"));
            if (!valid_trackpad_sensitivity(percent))
                throw std::invalid_argument("invalid trackpad sensitivity");
            if (percent != options_.trackpad_sensitivity_percent) {
                auto next = options_;
                next.trackpad_sensitivity_percent = int(percent);
                host_.save(next);
                options_ = next;
                if (session_)
                    session_->update_options(options_);
                last_status_ = 0;
            }
        } else if (name == "hold_durations") {
            exact_fields(event.get(), {"op", "short_hold_ms", "long_hold_ms"},
                         "invalid hold durations event");
            const auto short_hold_ms = json::integer(json::field(event.get(), "short_hold_ms"));
            const auto long_hold_ms = json::integer(json::field(event.get(), "long_hold_ms"));
            if (!valid_hold_durations(short_hold_ms, long_hold_ms))
                throw std::invalid_argument("invalid hold durations");
            if (short_hold_ms != options_.short_hold_ms || long_hold_ms != options_.long_hold_ms) {
                auto next = options_;
                next.short_hold_ms = int(short_hold_ms);
                next.long_hold_ms = int(long_hold_ms);
                host_.save(next);
                options_ = next;
                bindings_.reset();
                if (session_)
                    session_->update_options(options_);
                last_status_ = 0;
            }
        } else if (name == "popup_settings") {
            exact_fields(event.get(), {"op", "popup_size", "popup_position"},
                         "invalid tracking popup settings event");
            const auto popup = ui::PopupSettings::from_json(event.get());
            if (popup != options_.popup) {
                auto next = options_;
                next.popup = popup;
                host_.save(next);
                options_ = next;
                last_status_ = 0;
            }
        } else if (name == "origin_changed") {
            if (session_)
                session_->rebase(json::numbers<12>(json::field(event.get(), "transform")));
        } else if (name == "action")
            restart = action(event.get()) || restart;
    }
    if (!running_)
        return;
    const bool camera_ready = allow && options_.steam_shortcuts &&
                              (!options_.tracking_enabled ||
                               (!restart && !restart_shortcut && session_ && session_->acquired()));
    if (!options_.steam_shortcuts || !connected)
        camera_status_.reset();
    if (auto error = host_.camera_switch_error(camera_ready)) {
        camera_status_ = *error;
        host_.log(*error);
    }
    if (camera_requested && camera_ready) {
        try {
            host_.shortcut("camera_switch");
            camera_status_.reset();
        } catch (const std::runtime_error &error) {
            camera_status_ = error.what();
            host_.log(*camera_status_);
        }
    }
    try {
        if (restart || restart_shortcut || !options_.tracking_enabled)
            tracking_resume_.reset();
        if (session_ && (!options_.tracking_enabled || !awake || !connected)) {
            if (options_.tracking_enabled && !restart)
                tracking_resume_ = session_->checkpoint();
            send_op("hide");
            send_op("input_off");
            ui_enabled_ = false;
            close_session();
            tracking_problem_.reset();
        }
        if (restart) {
            retry_ = 0;
            if (session_)
                session_->acquire();
        }
        if (!options_.tracking_enabled)
            status_ = "Tracking disabled.";
        else if (!awake)
            status_ = "Waiting for Frame's head tracking. Put Frame on. If its own passthrough "
                      "also fails, restart Frame.";
        else if (!connected)
            status_ = "Waiting for gamepad. Connect it to Frame by Bluetooth.";
        if (options_.tracking_enabled && awake && connected && !session_ &&
            monotonic_() >= retry_) {
            session_ = host_.track(options_, tracking_resume_);
            if (!session_)
                throw std::runtime_error("tracking session was not created");
            tracking_resume_.reset();
        }
        const auto typing = keyboard_.update(latest_input_,
                                             session_ && options_.tracking_enabled && awake &&
                                                 ui_enabled_ && !capture_,
                                             monotonic_(), raw_());
        if (session_) {
            routed_.fired = restart ? BindingActions{} : fired;
            session_->binding_input(routed_);
            session_->controls(latest_input_, local_input && ui_enabled_ && !typing, typing);
            auto pose = session_->step(reports);
            tracking_problem_.reset();
            if (pose)
                host_.send(pose_message(*pose));
            if (auto presentation = session_->presentation())
                host_.send(std::move(presentation));
            status_ = session_->status;
        }
    } catch (const std::exception &error) {
        status_ = error.what();
        const bool asleep = status_.rfind("Headset asleep", 0) == 0;
        bool reconnect = dynamic_cast<const CameraDisconnected *>(&error) != nullptr;
        if (session_ && options_.tracking_enabled && !restart)
            tracking_resume_ = session_->checkpoint();
        send_op("hide");
        send_op("input_off");
        ui_enabled_ = false;
        keyboard_.update(std::nullopt, false, monotonic_(), raw_());
        try {
            close_session();
        } catch (const std::exception &cleanup) {
            status_ += " Cleanup: " + std::string(cleanup.what());
            reconnect = false;
        }
        tracking_problem_ = reconnect ? std::nullopt : std::optional(status_);
        retry_ = reconnect ? 0 : monotonic_() + (asleep ? .5 : retryable(error) ? 5 : 15);
        host_.log(status_);
    }
    if (keyboard_.typing != last_keyboard_typing_) {
        auto event = message("keyboard_typing");
        put(event.get(), "active", keyboard_.typing);
        host_.send(std::move(event));
        last_keyboard_typing_ = keyboard_.typing;
    }
    const auto now = monotonic_();
    if (keyboard_.observation && keyboard_.observation->visible && now - last_keyboard_log_ >= 1) {
        auto record = message("keyboard_health");
        put(record.get(), "typing", keyboard_.typing);
        const auto &observation = *keyboard_.observation;
        json_object_object_add(record.get(), "time", json_object_new_double(observation.time));
        put(record.get(), "visible", observation.visible);
        put(record.get(), "gaze_valid", observation.gaze_valid);
        put(record.get(), "gaze_on_keyboard", observation.gaze_on_keyboard);
        host_.log(json::encode(record.get()));
        last_keyboard_log_ = now;
    }
    if (now - last_status_ >= .2) {
        host_.debug_state(awake, connected, bool(session_), session_ && session_->acquired(),
                          status_);
        if (!session_) {
            if (options_.tracking_enabled && connected && awake && now < retry_)
                host_.send(tracking_feedback(raw_(), "error",
                                             "Tracking paused. Keep the gamepad connected. "
                                             "Controller Utils shows the error and retry status."));
            else {
                auto feedback = message("tracking_feedback");
                put(feedback.get(), "active", false);
                host_.send(std::move(feedback));
            }
        }
        auto value = options_.to_json();
        put(value.get(), "op", std::string("status"));
        const std::array<const std::optional<std::string> *, 7> problems{
            &tracking_problem_, &input_status_,     &shortcut_status_, &camera_status_,
            &system_status_,    &animation_status_, &keyboard_status_};
        const auto count = std::count_if(problems.begin(), problems.end(),
                                         [](const auto *problem) { return bool(*problem); });
        std::string display = tracking_problem_.value_or(status_);
        if (count) {
            display.clear();
            for (const auto *problem : problems) {
                if (!*problem)
                    continue;
                if (!display.empty())
                    display += " | ";
                display += ui_text(**problem, count > 1 ? 37 : 240);
            }
        }
        put(value.get(), "message", ui_text(display, 240));
        put(value.get(), "enabled", options_.tracking_enabled);
        put(value.get(), "gamepad_connected", connected);
        const auto *input = session_ ? &session_->input_state() : nullptr;
        put(value.get(), "status_attention",
            count || (input && (input->error ||
                                (keyboard_.typing && input->keyboard_health == "recovering"))));
        put(value.get(), "binding_capture", bool(capture_));
        put(value.get(), "pointer_label",
            ui_text(binding_summary(options_.effective_bindings()[BindingAction::Toggle]), 120));
        if (!binding_message_.empty())
            put(value.get(), "binding_message", binding_message_);
        if (auto update = host_.update_info(options_.automatic_updates, !awake))
            json_object_object_add(value.get(), "update", update.release());
        host_.send(std::move(value));
        host_.send(host_.app_info());
        last_status_ = now;
    }
}
} // namespace ct
