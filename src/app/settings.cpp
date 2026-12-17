#include "settings.h"
#include "interaction/gestures.h"
#include "platform/linux/files.h"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

namespace ct {
Settings load_settings(const std::filesystem::path &path) {
    if (!std::filesystem::exists(path))
        return {};
    auto saved = json::parse(read_file(path, 131072));
    return Settings::from_json(saved.get());
}
void save_settings(const std::filesystem::path &path, const Settings &options) {
    auto value = options.to_json();
    options.popup.write(value.get());
    Settings::from_json(value.get());
    atomic_write(path, json::encode(value.get()));
}
Settings Settings::from_json(json_object *value) {
    if (!value || json_object_get_type(value) != json_type_object)
        throw std::invalid_argument("invalid saved settings");
    constexpr std::array<const char *, 15> names{"brightness",
                                                 "smoothing_ms",
                                                 "tracking_enabled",
                                                 "autostart",
                                                 "pinned",
                                                 "pointer_buttons",
                                                 "steam_shortcuts",
                                                 "automatic_updates",
                                                 "pointer_angle_deg",
                                                 "trackpad_sensitivity_percent",
                                                 "short_hold_ms",
                                                 "long_hold_ms",
                                                 "popup_size",
                                                 "popup_position",
                                                 "bindings"};
    json_object_object_foreach(value, key, item) {
        (void)item;
        if (std::none_of(names.begin(), names.end(),
                         [&](const char *name) { return std::string(key) == name; }))
            throw std::invalid_argument("invalid saved settings");
    }
    json_object *required = nullptr;
    if (!json_object_object_get_ex(value, "brightness", &required) ||
        !json_object_object_get_ex(value, "smoothing_ms", &required))
        throw std::invalid_argument("invalid saved settings");
    Settings result;
    result.popup = ui::PopupSettings::from_json(value);
    auto integer = [&](const char *name, int maximum) {
        auto field = json::find(value, name);
        if (!field || json_object_get_type(field) != json_type_int ||
            json_object_get_int64(field) < 0 || json_object_get_int64(field) > maximum)
            throw std::invalid_argument(std::string("invalid ") + name);
        return int(json_object_get_int64(field));
    };
    result.brightness = integer("brightness", 100);
    result.smoothing_ms = integer("smoothing_ms", 150);
    json_object *angle = nullptr;
    if (json_object_object_get_ex(value, "pointer_angle_deg", &angle)) {
        const auto degrees = json::integer(angle);
        if (!valid_pointer_angle(degrees))
            throw std::invalid_argument("invalid pointer angle");
        result.pointer_angle_deg = int(degrees);
    }
    json_object *sensitivity = nullptr;
    if (json_object_object_get_ex(value, "trackpad_sensitivity_percent", &sensitivity)) {
        const auto percent = json::integer(sensitivity);
        if (!valid_trackpad_sensitivity(percent))
            throw std::invalid_argument("invalid trackpad sensitivity");
        result.trackpad_sensitivity_percent = int(percent);
    }
    json_object *short_hold = nullptr;
    if (json_object_object_get_ex(value, "short_hold_ms", &short_hold)) {
        const auto milliseconds = json::integer(short_hold);
        if (!valid_short_hold(milliseconds))
            throw std::invalid_argument("invalid short hold");
        result.short_hold_ms = int(milliseconds);
    }
    json_object *long_hold = nullptr;
    if (json_object_object_get_ex(value, "long_hold_ms", &long_hold)) {
        const auto milliseconds = json::integer(long_hold);
        if (!valid_long_hold(milliseconds))
            throw std::invalid_argument("invalid long hold");
        result.long_hold_ms = int(milliseconds);
    }
    if (!valid_hold_durations(result.short_hold_ms, result.long_hold_ms))
        throw std::invalid_argument("invalid hold durations");
    auto flag = [&](const char *name, bool current) {
        json_object *field = nullptr;
        if (!json_object_object_get_ex(value, name, &field))
            return current;
        if (!field || json_object_get_type(field) != json_type_boolean)
            throw std::invalid_argument(std::string("invalid ") + name);
        return bool(json_object_get_boolean(field));
    };
    result.tracking_enabled = flag("tracking_enabled", result.tracking_enabled);
    result.autostart = flag("autostart", result.autostart);
    result.pinned = flag("pinned", result.pinned);
    result.steam_shortcuts = flag("steam_shortcuts", result.steam_shortcuts);
    result.automatic_updates = flag("automatic_updates", result.automatic_updates);
    json_object *binding = nullptr;
    if (json_object_object_get_ex(value, "pointer_buttons", &binding)) {
        if (!binding || json_object_get_type(binding) != json_type_int ||
            json_object_get_int64(binding) < 0 ||
            uint64_t(json_object_get_int64(binding)) > ButtonMask ||
            (uint64_t(json_object_get_int64(binding)) & ~uint64_t(ButtonMask)))
            throw std::invalid_argument("invalid pointer binding");
        result.pointer_buttons = uint32_t(json_object_get_int64(binding));
    }
    result.bindings[BindingAction::Toggle][0] = result.pointer_buttons;
    json_object *values = nullptr;
    if (json_object_object_get_ex(value, "bindings", &values)) {
        result.bindings.read(values);
        result.pointer_buttons = result.bindings[BindingAction::Toggle][0];
    } else if (!result.pointer_buttons)
        throw std::invalid_argument("invalid pointer binding");
    return result;
}
Bindings Settings::effective_bindings() const {
    auto values = bindings;
    values[BindingAction::Toggle][0] = pointer_buttons;
    return values;
}
void Settings::set_bindings(const Bindings &values) {
    bindings = values;
    pointer_buttons = values[BindingAction::Toggle][0];
}
json::Value Settings::to_json() const {
    json::Value result(json_object_new_object());
    json_object_object_add(result.get(), "brightness", json_object_new_int(brightness));
    json_object_object_add(result.get(), "smoothing_ms", json_object_new_int(smoothing_ms));
    json_object_object_add(result.get(), "pointer_angle_deg",
                           json_object_new_int(pointer_angle_deg));
    if (trackpad_sensitivity_percent != DefaultTrackpadSensitivity)
        json_object_object_add(result.get(), "trackpad_sensitivity_percent",
                               json_object_new_int(trackpad_sensitivity_percent));
    if (short_hold_ms != DefaultShortHoldMs)
        json_object_object_add(result.get(), "short_hold_ms", json_object_new_int(short_hold_ms));
    if (long_hold_ms != DefaultLongHoldMs)
        json_object_object_add(result.get(), "long_hold_ms", json_object_new_int(long_hold_ms));
    if (popup != ui::PopupSettings{})
        popup.write(result.get());
    json_object_object_add(result.get(), "tracking_enabled",
                           json_object_new_boolean(tracking_enabled));
    json_object_object_add(result.get(), "autostart", json_object_new_boolean(autostart));
    json_object_object_add(result.get(), "pinned", json_object_new_boolean(pinned));
    json_object_object_add(result.get(), "pointer_buttons", json_object_new_int64(pointer_buttons));
    json_object_object_add(result.get(), "steam_shortcuts",
                           json_object_new_boolean(steam_shortcuts));
    if (!automatic_updates)
        json_object_object_add(result.get(), "automatic_updates", json_object_new_boolean(false));
    auto legacy = Bindings{};
    if (pointer_buttons)
        legacy[BindingAction::Toggle][0] = pointer_buttons;
    const auto values = effective_bindings();
    if (values != legacy)
        values.write(result.get());
    return result;
}
} // namespace ct
