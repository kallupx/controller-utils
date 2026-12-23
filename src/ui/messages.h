#pragma once
#include "body_pose.h"
#include "interaction/bindings.h"
#include "interaction/hold_durations.h"
#include "interaction/pointer_angle.h"
#include "interaction/trackpad_sensitivity.h"
#include "popup_settings.h"
#include <functional>
#include <tuple>
#include <variant>
#include <vector>

namespace ct::ui {
enum class Operation { ShowSettings, InputToggle, InputOff, Hide, Quit };
struct KeyboardTyping {
    bool active;
};
struct SoftwareUpdate {
    std::string message;
    bool automatic, busy, ready;

    bool operator==(const SoftwareUpdate &other) const {
        return std::tie(message, automatic, busy, ready) ==
               std::tie(other.message, other.automatic, other.busy, other.ready);
    }
};
struct Status {
    std::string message;
    bool enabled, binding_capture, steam_shortcuts, autostart, pinned;
    int smoothing;
    int pointer_angle_deg, trackpad_sensitivity_percent;
    int short_hold_ms = DefaultShortHoldMs, long_hold_ms = DefaultLongHoldMs;
    std::optional<bool> gamepad_connected, status_attention;
    std::optional<SoftwareUpdate> update;
    PopupSettings popup;
    Bindings bindings;
    std::string binding_message;

  private:
    auto fields() const -> decltype(auto) {
        return std::tie(message, enabled, binding_capture, steam_shortcuts, autostart, pinned,
                        smoothing, pointer_angle_deg, trackpad_sensitivity_percent, short_hold_ms,
                        long_hold_ms, gamepad_connected, status_attention, update, popup.size,
                        popup.position, bindings, binding_message);
    }

  public:
    bool operator==(const Status &other) const {
        return fields() == other.fields();
    }
};
struct AppInfo {
    std::string version;
    bool recording = false, debug_available = false, debug_busy = false;
    std::string debug_message;

    bool operator==(const AppInfo &other) const {
        return std::tie(version, recording, debug_available, debug_busy, debug_message) ==
               std::tie(other.version, other.recording, other.debug_available, other.debug_busy,
                        other.debug_message);
    }
};
struct Controls {
    double time;
    uint32_t buttons;
    std::array<float, 2> triggers, left_stick, right_stick;
    std::array<float, 3> left_pad, right_pad;
};
struct Feedback {
    bool active;
    std::string state, message;
    double time = 0, progress = -1;
};
using Command = std::variant<Operation, KeyboardTyping, std::unique_ptr<Status>, AppInfo, Controls,
                             Feedback, BodyPose>;
static_assert(sizeof(Command) <= 96);

struct Action {
    std::string name;
};
struct PointerEnabled {
    bool enabled;
};
struct PointerAngle {
    int degrees;
};
struct TrackpadSensitivity {
    int percent;
};
struct HoldDurations {
    int short_hold_ms, long_hold_ms;
};
struct PopupChanged {
    PopupSettings settings;
};
struct KeyboardState {
    double time;
    bool visible, gaze_valid, gaze_on_keyboard;
};
struct BindingEdit {
    std::string kind;
    std::optional<BindingAction> action;
    size_t slot = 0;
    std::optional<BindingMode> mode = {};
};
struct OriginChanged {
    std::array<double, 12> transform;
};
struct Quit {};
using Event = std::variant<Action, PointerEnabled, PointerAngle, TrackpadSensitivity, HoldDurations,
                           PopupChanged, KeyboardState, OriginChanged, BindingEdit, Quit>;
using EventSink = std::function<void(Event)>;
} // namespace ct::ui
