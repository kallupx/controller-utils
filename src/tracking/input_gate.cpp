#include "input_gate.h"
#include "interaction/gestures.h"
#include "steamvr/optical_socket.h"
#include <algorithm>

namespace ct {
namespace {
FileDescriptor connect_gate(const char *channel, bool *no_listener = nullptr) {
    FileDescriptor gate(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    sockaddr_un address{};
    const auto length = optical::address(address, channel);
    if (no_listener)
        *no_listener = false;
    if (!gate)
        return {};
    if (connect(gate.get(), reinterpret_cast<sockaddr *>(&address), length)) {
        if (no_listener)
            *no_listener = errno == ECONNREFUSED;
        return {};
    }
    if (!optical::same_user(gate.get()))
        return {};
    return gate;
}
} // namespace

InputGateController::InputGateController(RuntimeView &runtime, ControllerDevice &device,
                                         const std::string &serial)
    : runtime(runtime), device(device), serial(serial),
      virtual_serial("controllerutils-sc26-input-" + serial) {}

void InputGateController::open(const SteamUiFactory &ui) {
    try {
        filter = ui(serial, false);
    } catch (const std::exception &error) {
        input.error = error.what();
    }
}

void InputGateController::controls(const std::optional<ControllerInput> &report, bool enabled,
                                   bool typing) {
    input.enabled = enabled;
    input.typing = typing;
    if (report && (!input.received || report->received > *input.received)) {
        const auto &state = report->report;
        auto controls = input_controls(state);
        // Leave Steam with released controls before the controller switches streams.
        input.gamepad_neutral = !(state.buttons & ButtonMask) && !controls.pad_touch &&
                                !controls.scroll_touch && controls.trigger < .1 &&
                                controls.grip < .1 &&
                                std::hypot(state.left_stick[0], state.left_stick[1]) < .2 &&
                                std::hypot(state.right_stick[0], state.right_stick[1]) < .2;
        const auto previous = input.received && report->received - *input.received <= .15
                                  ? input.input.value_or(InputControls{})
                                  : InputControls{};
        const auto pressed = [](bool touched, double pressure, bool held) {
            return touched && pressure >= (held ? .075 : .12);
        };
        controls.pad_click |=
            pressed(controls.pad_touch, report->report.right_pad[2], previous.pad_click);
        controls.scroll_click |=
            pressed(controls.scroll_touch, report->report.left_pad[2], previous.scroll_click);
        input.input = controls;
        input.buttons = report->report.buttons;
        input.received = report->received;
    }
}
bool InputGateController::confirm_input_gate(int index, double now) {
    if (index < 0 || index >= 16) {
        input_gate.reset();
        gate_index = -1;
        gate_sent = gate_confirmed = 0;
        return false;
    }
    if (!input_gate)
        return false;
    if (gate_index != index || now - gate_sent >= .15) {
        gate_sent = now;
        int32_t value = index;
        if (gate_index != index)
            gate_confirmed = 0;
        gate_index = index;
        if (send(input_gate.get(), &value, sizeof(value), MSG_NOSIGNAL) != sizeof(value)) {
            input_gate.reset();
            gate_index = -1;
            gate_confirmed = 0;
            return false;
        }
    }
    int32_t ack;
    while (true) {
        const auto n = recv(input_gate.get(), &ack, sizeof(ack), MSG_TRUNC);
        if (n < 0 && errno == EAGAIN)
            break;
        if (n != sizeof(ack)) {
            input_gate.reset();
            gate_index = -1;
            gate_confirmed = 0;
            return false;
        }
        if (ack == index)
            gate_confirmed = now;
    }
    return gate_confirmed && now - gate_confirmed < .45;
}
void InputGateController::clear_filter_confirmation(double now) {
    input.filter_active = false;
    input.filter_index.reset();
    input.filter_confirmed.reset();
    filter_epoch = now;
}
bool InputGateController::update_beam(double now) {
    if (!input.native_active || !input.activation_confirmed || !input.input ||
        !input.input->pad_touch) {
        beam_gate.reset();
        beam_sent = 0;
        return update_cursor(input.native_active && input.activation_confirmed && input.input
                                 ? MenuCursor::Laser
                                 : MenuCursor::Inactive,
                             now);
    }
    if (beam_gate && now - beam_sent < .15)
        return false;
    if (cursor_mode == MenuCursor::Touchpad && now - cursor_updated < .02)
        return cursor_only;
    const auto index = runtime.primary_dashboard_device();
    if (!index || *index >= vr::k_unMaxTrackedDeviceCount ||
        runtime.serial(*index) != virtual_serial) {
        beam_gate.reset();
        beam_sent = 0;
        return update_cursor(MenuCursor::Inactive, now);
    }
    if (!beam_sent || now - beam_sent >= .15) {
        beam_sent = now;
        if (!beam_gate)
            beam_gate = connect_gate("beam");
        const int32_t device_index = *index;
        if (beam_gate && send(beam_gate.get(), &device_index, sizeof(device_index), MSG_NOSIGNAL) !=
                             sizeof(device_index))
            beam_gate.reset();
    }
    return update_cursor(beam_gate ? MenuCursor::Inactive : MenuCursor::Touchpad, now);
}
bool InputGateController::update_cursor(MenuCursor mode, double now) {
    if (mode != cursor_mode || now - cursor_updated >= .02) {
        cursor_mode = mode;
        cursor_updated = now;
        cursor_only = runtime.set_menu_cursor(mode);
    }
    return cursor_only;
}
bool InputGateController::update(bool has_pose, double mono, bool publish) {
    const bool wanted = has_pose && input.enabled && input.received && mono - *input.received < .15;
    bool claim = wanted && filter && mono >= filter_retry;
    if (claim && !input.native_active && !input_gate && mono >= gate_retry) {
        input_gate = connect_gate("input", &input_gate_absent);
        gate_retry = input_gate ? 0 : mono + .75;
        input_gate_seen |= bool(input_gate);
    }
    // Steam clients without the native input gate need the controller’s dedicated Bluetooth stream.
    const bool bluetooth_menu = input_gate_absent && !input_gate_seen;
    claim = claim && (input_gate || (bluetooth_menu && !(input.buttons & 0x10010)));
    const bool filtered = claim && input.filter_active && input.filter_confirmed &&
                          mono - *input.filter_confirmed < .75;
    const bool was_active = input.native_active;
    const bool bluetooth_active =
        device.menu_reports(filtered && bluetooth_menu && (was_active || input.gamepad_neutral));
    input.native_active =
        filtered && (bluetooth_menu ? bluetooth_active
                                    : confirm_input_gate(input.filter_index.value_or(-1), mono));
    if (claim && !input.native_active &&
        (was_active || (input.filter_requested && mono - filter_attempt >= .45))) {
        filter_retry = mono + .75;
        claim = false;
    }
    if (!claim)
        confirm_input_gate(-1, mono);
    if (filter) {
        try {
            if (claim != input.filter_requested || input.typing != input.filter_typing ||
                mono - last_filter >= .15) {
                if (claim != input.filter_requested || input.typing != input.filter_typing) {
                    clear_filter_confirmation(mono);
                    if (claim && !input.filter_requested)
                        filter_attempt = mono;
                }
                FilterRequest req;
                req.enabled = claim;
                req.typing = input.typing;
                req.details = claim || input.typing;
                if (input.input) {
                    req.touches = unsigned(input.input->scroll_touch) |
                                  (unsigned(input.input->pad_touch) << 1);
                    req.held = input.buttons != 0 ||
                               std::max(input.input->trigger, input.input->grip) > .1;
                }
                filter->send(req);
                input.filter_requested = claim;
                input.filter_typing = input.typing;
                last_filter = mono;
            }
            for (auto &event : filter->poll()) {
                if (auto *ack = std::get_if<FilterState>(&event); ack && ack->serial == serial &&
                                                                  ack->time >= filter_epoch &&
                                                                  ack->time <= mono + .02) {
                    input.filter_active = ack->active;
                    input.filter_index =
                        ack->active ? std::optional<int>(ack->index) : std::nullopt;
                    input.filter_confirmed = ack->time;
                    input.keyboard_health = ack->keyboard_health;
                    input.error.reset();
                } else if (auto *err = std::get_if<FilterError>(&event))
                    throw std::runtime_error(err->message);
            }
        } catch (const std::exception &e) {
            input.error = e.what();
            clear_filter_confirmation(mono);
            input.native_active = false;
            confirm_input_gate(-1, mono);
            filter_retry = mono + .75;
        }
    }
    if (!input.native_active) {
        device.menu_reports(false);
        input.activation_confirmed = false;
    }
    if (publish && input.native_active && !input.activation_confirmed) {
        const auto index = runtime.primary_dashboard_device();
        input.activation_confirmed = index && runtime.serial(*index) == virtual_serial;
    }
    return update_beam(mono);
}
InputControls InputGateController::virtual_controls() const {
    auto controls = input.input.value_or(InputControls{});
    controls.activate = !input.activation_confirmed;
    return controls;
}
void InputGateController::disconnect() {
    device.menu_reports(false);
    input_gate.reset();
    beam_gate.reset();
    runtime.set_menu_cursor(MenuCursor::Inactive);
}
void InputGateController::close() {
    if (filter)
        filter->close();
}
} // namespace ct
