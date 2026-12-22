#pragma once
#include "session_view.h"
#include "controller/device.h"
#include "steamvr/runtime.h"
#include "steamvr/steam_ui.h"

namespace ct {
class InputGateController {
    RuntimeView &runtime;
    ControllerDevice &device;
    const std::string serial, virtual_serial;
    struct InputState : TrackingInputState {
        std::optional<InputControls> input;
        std::optional<double> received, filter_confirmed;
        std::optional<int> filter_index;
        uint32_t buttons = 0;
        bool enabled = false, typing = false, native_active = false, activation_confirmed = false;
        bool gamepad_neutral = false;
        bool filter_requested = false, filter_active = false, filter_typing = false;
    } input;
    std::unique_ptr<SteamUiSession> filter;
    FileDescriptor input_gate, beam_gate;
    double gate_sent = 0, gate_confirmed = 0, gate_retry = 0, beam_sent = 0;
    double filter_attempt = 0, filter_retry = 0, last_filter = 0, filter_epoch = 0;
    double cursor_updated = 0;
    bool input_gate_seen = false, input_gate_absent = false, cursor_only = false;
    MenuCursor cursor_mode = MenuCursor::Inactive;
    int gate_index = -1;
    bool confirm_input_gate(int index, double now);
    void clear_filter_confirmation(double now);
    bool update_beam(double now);
    bool update_cursor(MenuCursor mode, double now);

  public:
    InputGateController(RuntimeView &runtime, ControllerDevice &device, const std::string &serial);
    void open(const SteamUiFactory &ui);
    void controls(const std::optional<ControllerInput> &report, bool enabled, bool typing);
    bool update(bool has_pose, double now, bool publish);
    void disconnect();
    void close();
    InputControls virtual_controls() const;
    bool active() const {
        return input.native_active;
    }
    const TrackingInputState &state() const {
        return input;
    }
};
} // namespace ct
