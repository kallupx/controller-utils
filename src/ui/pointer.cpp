#include "pointer.h"
#include "gaze.h"

namespace ct::ui {
ControllerPointer::ControllerPointer(Vr &runtime, EventSink events)
    : vr(runtime), emit(std::move(events)) {
    if (vr.system)
        for (size_t i = 0; i < projection.size(); ++i) {
            const auto eye = static_cast<vr::EVREye>(i);
            projection[i] = vr.system->GetProjectionMatrix(eye, .05f, 50);
            head_from_eye[i] = matrix(vr.system->GetEyeToHeadTransform(eye));
        }
}
std::string_view ControllerPointer::show_input_state() const {
    return enabled ? (keyboard_typing ? "Typing with both pads" : "Aim or swipe") : "Off";
}
bool ControllerPointer::accept(const ct::ui::Command &command) {
    if (const auto op = std::get_if<ct::ui::Operation>(&command)) {
        if (*op == ct::ui::Operation::InputToggle) {
            set_enabled(!enabled);
            return true;
        }
        if (*op == ct::ui::Operation::InputOff) {
            set_enabled(false);
            return true;
        }
        return false;
    }
    if (const auto next = std::get_if<ct::ui::KeyboardTyping>(&command)) {
        keyboard_typing = next->active;
        return true;
    }
    const auto next = std::get_if<ct::ui::Controls>(&command);
    if (!next)
        return false;
    if (!std::isfinite(next->time) || next->time <= controls.time)
        throw std::runtime_error("invalid controller input time");
    const auto in_range = [](float value, float min, float max) {
        return value >= min && value <= max;
    };
    for (size_t i = 0; i < 2; ++i)
        if (!in_range(next->triggers[i], 0, 1) || !in_range(next->left_stick[i], -1, 1) ||
            !in_range(next->right_stick[i], -1, 1) || !in_range(next->left_pad[i], -1, 1) ||
            !in_range(next->right_pad[i], -1, 1))
            throw std::runtime_error("controller input outside range");
    if (!in_range(next->left_pad[2], 0, 2) || !in_range(next->right_pad[2], 0, 2))
        throw std::runtime_error("controller pressure outside range");
    controls = *next;
    return true;
}

void ControllerPointer::set_enabled(bool value) {
    if (enabled == value)
        return;
    grip_known = grip_down = 0;
    enabled = value;
    emit(PointerEnabled{value});
}
void ControllerPointer::grips(const ct::steamvr::GripState &state) {
    const auto pressed = state.down & state.valid & grip_known & ~grip_down;
    grip_known = state.valid;
    grip_down = state.down & state.valid;
    if (enabled && pressed)
        set_enabled(false);
}
void ControllerPointer::keyboard_state(const std::optional<ct::Matrix> &head, double now) {
    if (now - keyboard_time < .05)
        return;
    keyboard_time = now;
    vr::VROverlayHandle_t keyboard = 0;
    const bool visible = !vr.overlay->FindOverlay("valve.steam.gamepadui.keyboard", &keyboard) &&
                         vr.overlay->IsOverlayVisible(keyboard);
    if (!visible && !keyboard_visible)
        return;
    keyboard_visible = visible;
    vr::HmdVector2_t ndc[2]{};
    const bool valid =
        visible && enabled && head && vr.system->GetEyeTrackedFoveationCenter(&ndc[0], &ndc[1]);
    bool hit = false;
    if (valid)
        for (int i = 0; i < 2; ++i) {
            const auto ray =
                ct::gaze_ray(ndc[i], projection[i], ct::multiply(*head, head_from_eye[i]));
            if (!ray)
                continue;
            vr::VROverlayIntersectionParams_t query{};
            query.eOrigin = vr::TrackingUniverseStanding;
            for (int axis = 0; axis < 3; ++axis) {
                query.vSource.v[axis] = ray->origin[axis];
                query.vDirection.v[axis] = ray->direction[axis];
            }
            vr::VROverlayIntersectionResults_t result{};
            hit |= vr.overlay->ComputeOverlayIntersection(keyboard, &query, &result) &&
                   std::isfinite(result.fDistance) && result.fDistance > 0 && result.fDistance < 10;
        }
    emit(ct::ui::KeyboardState{now, visible, valid, hit});
}
void ControllerPointer::update(const std::optional<Matrix> &head, double now) {
    if (!head || now - controls.time > .1 || now - controls.time < -.02)
        set_enabled(false);
    if (enabled && now - grip_time >= .02) {
        grip_time = now;
        grips(vr.controller_input.grips(*vr.system));
    }
    keyboard_state(head, now);
}
} // namespace ct::ui
