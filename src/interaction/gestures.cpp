#include "gestures.h"
#include <algorithm>
#include <cmath>
#include <bitset>
#include <stdexcept>

namespace ct {
std::string binding_label(uint32_t buttons) {
    if (buttons == 0x20080)
        return "L4 + R4";
    std::string result;
    for (const auto &button : ButtonLabels) {
        if (!(buttons & button.mask))
            continue;
        if (!result.empty())
            result += " + ";
        result += button.label;
    }
    return result;
}
std::optional<uint32_t> BindingCapture::update(std::optional<uint32_t> buttons, double now) {
    if (now >= deadline)
        return 0;
    if (!buttons)
        return {};
    *buttons &= ButtonMask;
    if (!armed) {
        armed = *buttons == 0;
        return {};
    }
    if (*buttons && !started)
        started = now;
    if (pending && !(pending & *buttons))
        return pending;
    if (std::bitset<32>(*buttons).count() > std::bitset<32>(pending).count())
        pending = *buttons;
    if (pending && now - *started >= .2)
        return pending;
    return {};
}
void KeyboardMode::observe(const KeyboardObservation &event, double now) {
    if (!std::isfinite(event.time) || event.time <= 0 || event.time - now > .02 ||
        (event.gaze_on_keyboard && !(event.visible && event.gaze_valid)))
        throw std::invalid_argument("Invalid native keyboard observation.");
    if (!observation || event.time > observation->time)
        observation = event;
}
bool KeyboardMode::update(const std::optional<ControllerInput> &input, bool enabled,
                          double received, double now) {
    const bool fresh =
        input && received - input->received >= -.02 && received - input->received <= .15;
    if (!enabled) {
        typing = false;
        released_at.reset();
        contact = fresh && (input->report.buttons & 0x02200000);
        return false;
    }
    if (!fresh)
        return typing;
    const bool touch = input->report.buttons & 0x02200000;
    const bool held = (input->report.buttons & ButtonMask) ||
                      std::max(input->report.triggers[0], input->report.triggers[1]) > .1;
    if (typing) {
        if (touch || held)
            released_at.reset();
        else if (!released_at)
            released_at = received;
        else if (received - *released_at >= .2) {
            typing = false;
            released_at.reset();
        }
    } else if (touch && !contact && !held) {
        typing = observation && now - observation->time >= -.02 && now - observation->time <= .2 &&
                 observation->gaze_on_keyboard;
    }
    contact = touch;
    return typing;
}
} // namespace ct
