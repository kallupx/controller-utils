#include "application.h"
#include "platform/linux/error.h"
#include "platform/linux/resource.h"
#include "tracking/math.h"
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
template <size_t N> std::array<float, N> floats(const std::array<double, N> &input) {
    std::array<float, N> result;
    std::copy(input.begin(), input.end(), result.begin());
    return result;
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
}
Application::~Application() {
    try {
        close();
    } catch (const std::exception &error) {
        std::cerr << "Controller Utils shutdown: " << error.what() << '\n';
    }
}
void Application::update_options(Settings next, bool slider, bool tracking) {
    if (slider)
        settings_save_at_ = monotonic_() + .4;
    else {
        host_.save(next);
        settings_save_at_.reset();
    }
    options_ = std::move(next);
    if (tracking && session_)
        session_->update_options(options_);
    last_status_ = 0;
}
void Application::flush_settings() {
    if (settings_save_at_) {
        host_.save(options_);
        settings_save_at_.reset();
    }
}
void Application::close_session() {
    auto closing = std::move(session_);
    if (closing)
        closing->close();
}
void Application::close() {
    running_ = false;
    try {
        close_session();
    } catch (...) {
        flush_settings();
        throw;
    }
    flush_settings();
}

bool Application::action(const std::string &name) {
    auto next = options_;
    if (name == "quit")
        running_ = false;
    else if (name == "toggle") {
        next.tracking_enabled = !options_.tracking_enabled;
        update_options(std::move(next), false, false);
        retry_ = 0;
    } else if (name == "autostart") {
        host_.autostart(!options_.autostart);
        next.autostart = !options_.autostart;
        update_options(std::move(next), false, false);
    } else if (name == "automatic_updates") {
        next.automatic_updates = !options_.automatic_updates;
        update_options(std::move(next), false, false);
    } else if (name == "check_updates" || name == "apply_update") {
        host_.update(name == "apply_update");
    } else if (name == "debug_logging" || name == "save_debug_log") {
        host_.debug_action(name == "save_debug_log");
    } else if (name == "input_toggle")
        host_.send(ui::Operation::InputToggle);
    else if (name == "pinned") {
        next.pinned = !options_.pinned;
        update_options(std::move(next), false, false);
    } else if (name == "steam_shortcuts") {
        const auto values = options_.effective_bindings();
        const auto &toggle = values[BindingAction::Toggle];
        if (std::any_of(toggle.begin(), toggle.end(),
                        [](uint32_t buttons) { return buttons & SteamButton; }))
            input_status_ =
                std::string("Choose a different pointer button before enabling Steam shortcuts.");
        else {
            input_status_.reset();
            next.steam_shortcuts = !options_.steam_shortcuts;
            update_options(std::move(next), false, false);
        }
    } else if (name == "recenter" && session_) {
        session_->recenter();
        host_.send(ui::Operation::Hide);
    } else if (name == "acquire" && options_.tracking_enabled) {
        host_.send(ui::Operation::Hide);
        return true;
    } else if (name == "brightness_down" || name == "brightness_up" || name == "smoothing_down" ||
               name == "smoothing_up") {
        const bool brightness = name.rfind("brightness", 0) == 0;
        auto &value = brightness ? next.brightness : next.smoothing_ms;
        value = std::clamp(value + (name.find("_up") != std::string::npos ? 10 : -10), 0,
                           brightness ? 100 : 150);
        if (value != (brightness ? options_.brightness : options_.smoothing_ms))
            update_options(std::move(next));
    }
    return false;
}

void Application::save_bindings(const Bindings &values) {
    auto next = options_;
    next.set_bindings(values);
    if (values != options_.effective_bindings())
        update_options(std::move(next));
    bindings_.reset();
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

void Application::edit_binding(const ui::BindingEdit &edit) {
    const auto &[kind, action, slot, mode] = edit;
    if ((kind == "activation") != mode.has_value())
        throw std::invalid_argument("Invalid binding activation.");
    capture_.reset();
    binding_message_.clear();
    last_status_ = 0;
    if (kind == "cancel")
        return;
    if (kind == "reset_all") {
        save_bindings({});
        return;
    }
    if (!action || binding_index(*action) >= BindingCount || slot >= BindingSlots)
        throw std::invalid_argument("Invalid binding edit.");
    capture_action_ = *action;
    capture_slot_ = slot;
    if (kind == "capture") {
        capture_.emplace(monotonic_());
        bindings_.reset();
    } else if (kind == "clear") {
        apply_binding(0);
    } else if (kind == "activation") {
        auto values = options_.effective_bindings();
        if (!mode || *mode > BindingMode::Hold || !values.set_mode(*action, capture_slot_, *mode))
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
    host_.events(events_);
    // A close/focus loss or a click starting capture takes precedence over this report batch.
    for (const auto &event : events_)
        if (in_dashboard)
            if (const auto edit = std::get_if<ui::BindingEdit>(&event))
                edit_binding(*edit);
    if ((!in_dashboard || !connected) && capture_) {
        capture_.reset();
        bindings_.reset();
        last_status_ = 0;
    }
    if (!in_dashboard && ui_enabled_) {
        host_.send(ui::Operation::InputOff);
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
    } catch (const std::runtime_error &error) {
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
                                 local_input && fresh);
                last_status_ = 0;
            }
            return;
        }
        routed_ = bindings_.update(values, eligible, latest_buttons_, time, local_input && fresh);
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
        host_.send(ui::Operation::InputToggle);
    if (sample) {
        latest_input_ = sample;
        const auto &r = sample->report;
        host_.send(ui::Controls{sample->received + (raw_() - monotonic_()), r.buttons,
                                floats(r.triggers), floats(r.left_stick), floats(r.right_stick),
                                floats(r.left_pad), floats(r.right_pad)});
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
        } catch (const std::runtime_error &error) {
            feature_status = error.what();
            host_.log(*feature_status);
        }
    }
    if (!shortcut_animation_error_) {
        try {
            host_.shortcut_progress(routed_.recenter);
        } catch (const std::runtime_error &error) {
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
        host_.send(ui::Operation::ShowSettings);
        show_settings_ = false;
    }
    const bool restart_shortcut = fired_action(BindingAction::Restart);
    bool restart = false;
    for (const auto &event : events_) {
        if (const auto state = std::get_if<ui::KeyboardState>(&event)) {
            keyboard_.observe(
                {state->time, state->visible, state->gaze_valid, state->gaze_on_keyboard}, raw_());
        } else if (const auto pointer = std::get_if<ui::PointerEnabled>(&event)) {
            ui_enabled_ = pointer->enabled && in_dashboard;
        } else if (const auto angle = std::get_if<ui::PointerAngle>(&event)) {
            if (!valid_pointer_angle(angle->degrees))
                throw std::invalid_argument("invalid pointer angle");
            if (angle->degrees != options_.pointer_angle_deg) {
                auto next = options_;
                next.pointer_angle_deg = angle->degrees;
                update_options(std::move(next), true);
            }
        } else if (const auto sensitivity = std::get_if<ui::TrackpadSensitivity>(&event)) {
            if (!valid_trackpad_sensitivity(sensitivity->percent))
                throw std::invalid_argument("invalid trackpad sensitivity");
            if (sensitivity->percent != options_.trackpad_sensitivity_percent) {
                auto next = options_;
                next.trackpad_sensitivity_percent = sensitivity->percent;
                update_options(std::move(next), true);
            }
        } else if (const auto popup = std::get_if<ui::PopupChanged>(&event)) {
            if (size_t(popup->settings.size) >= ui::popup_size_labels.size() ||
                size_t(popup->settings.position) >= ui::popup_position_labels.size())
                throw std::invalid_argument("invalid tracking popup settings");
            if (popup->settings != options_.popup) {
                auto next = options_;
                next.popup = popup->settings;
                update_options(std::move(next), false, false);
            }
        } else if (const auto origin = std::get_if<ui::OriginChanged>(&event)) {
            if (session_)
                validate_pose(origin->transform);
        } else if (const auto request = std::get_if<ui::Action>(&event)) {
            restart = action(request->name) || restart;
        } else if (std::holds_alternative<ui::Quit>(event)) {
            running_ = false;
        }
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
            host_.send(ui::Operation::Hide);
            host_.send(ui::Operation::InputOff);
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
                host_.send(ui::body_pose(*pose));
            if (auto presentation = session_->presentation()) {
                auto feedback = ui::command(presentation.get());
                if (!feedback || !std::holds_alternative<ui::Feedback>(*feedback))
                    throw std::runtime_error("Unsupported tracking presentation");
                host_.send(std::move(*feedback));
            }
            status_ = session_->status;
        }
    } catch (const std::exception &error) {
        status_ = error.what();
        const bool asleep = status_.rfind("Headset asleep", 0) == 0;
        bool reconnect = dynamic_cast<const CameraDisconnected *>(&error) != nullptr;
        if (session_ && options_.tracking_enabled && !restart)
            tracking_resume_ = session_->checkpoint();
        host_.send(ui::Operation::Hide);
        host_.send(ui::Operation::InputOff);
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
        host_.send(ui::KeyboardTyping{keyboard_.typing});
        last_keyboard_typing_ = keyboard_.typing;
    }
    const auto now = monotonic_();
    if (settings_save_at_ && now >= *settings_save_at_)
        flush_settings();
    if (host_.debug_recording() && keyboard_.observation && keyboard_.observation->visible &&
        now - last_keyboard_log_ >= 1) {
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
                host_.send(ui::Feedback{true, "error",
                                        "Tracking paused. Keep the gamepad connected. "
                                        "Controller Utils shows the error and retry status.",
                                        raw_()});
            else
                host_.send(ui::Feedback{});
        }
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
        const auto *input = session_ ? &session_->input_state() : nullptr;
        ui::Status status{
            ui_text(display, 240),
            options_.tracking_enabled,
            bool(capture_),
            options_.steam_shortcuts,
            options_.autostart,
            options_.pinned,
            options_.smoothing_ms,
            options_.pointer_angle_deg,
            options_.trackpad_sensitivity_percent,
            connected,
            bool(count || (input && (input->error || (keyboard_.typing &&
                                                      input->keyboard_health == "recovering")))),
            host_.update_info(options_.automatic_updates, !awake),
            options_.popup,
            options_.effective_bindings(),
            binding_message_};
        if (!last_ui_status_ || !(status == *last_ui_status_)) {
            last_ui_status_ = status;
            host_.send(std::make_unique<ui::Status>(std::move(status)));
        }
        auto info = host_.app_info();
        if (!last_app_info_ || !(info == *last_app_info_)) {
            last_app_info_ = info;
            host_.send(std::move(info));
        }
        last_status_ = now;
    }
}
} // namespace ct
