#pragma once
#include "interaction/bindings.h"
#include "interaction/hold_durations.h"
#include "interaction/pointer_angle.h"
#include "interaction/trackpad_sensitivity.h"
#include "platform/json.h"
#include "ui/popup_settings.h"
#include <cstdint>
#include <filesystem>

namespace ct {
struct Settings {
    int brightness = 100, smoothing_ms = 20;
    int pointer_angle_deg = DefaultPointerAngle;
    int trackpad_sensitivity_percent = DefaultTrackpadSensitivity;
    int short_hold_ms = DefaultShortHoldMs, long_hold_ms = DefaultLongHoldMs;
    HoldTimings hold_timings() const {
        return {short_hold_ms, long_hold_ms};
    }
    bool tracking_enabled = true, autostart = true, pinned = true;
    uint32_t pointer_buttons = 0x80;
    Bindings bindings;
    Bindings effective_bindings() const;
    void set_bindings(const Bindings &values);
    bool steam_shortcuts = true, automatic_updates = true;
    ui::PopupSettings popup;
    static Settings from_json(json_object *value);
    json::Value to_json() const;
};
Settings load_settings(const std::filesystem::path &path);
void save_settings(const std::filesystem::path &path, const Settings &options);
} // namespace ct
