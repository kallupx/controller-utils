#pragma once
#include "messages.h"
#include "vr.h"

namespace ct::ui {
struct ControllerPointer {
    Vr &vr;
    EventSink emit;
    Controls controls{};
    double keyboard_time = 0, grip_time = 0;
    uint64_t grip_known = 0, grip_down = 0;
    bool enabled = false, keyboard_typing = false, keyboard_visible = false;
    std::array<vr::HmdMatrix44_t, 2> projection;
    std::array<Matrix, 2> head_from_eye;

    ControllerPointer(Vr &runtime, EventSink events);
    void refresh_eyes();
    bool accept(const Command &command);
    void set_enabled(bool value);
    void grips(const steamvr::GripState &state);
    std::string_view show_input_state() const;
    void keyboard_state(const std::optional<Matrix> &head, double now);
    void update(const std::optional<Matrix> &head, double now);
};
} // namespace ct::ui
