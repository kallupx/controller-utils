#include "settings.h"
#include "interaction/gestures.h"
#include "platform/linux/files.h"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

namespace ct {
namespace {
int bounded_integer(int64_t value, const char *name, int maximum) {
    if (value < 0 || value > maximum)
        throw std::invalid_argument(std::string("invalid ") + name);
    return int(value);
}
int pointer_angle(int64_t value) {
    if (!valid_pointer_angle(value))
        throw std::invalid_argument("invalid pointer angle");
    return int(value);
}
int trackpad_sensitivity(int64_t value) {
    if (!valid_trackpad_sensitivity(value))
        throw std::invalid_argument("invalid trackpad sensitivity");
    return int(value);
}
} // namespace
Settings load_settings(const std::filesystem::path &path) {
    if (!std::filesystem::exists(path))
        return {};
    auto saved = json::parse(read_file(path, 131072));
    return Settings::from_json(saved.get());
}
void save_settings(const std::filesystem::path &path, const Settings &options) {
    auto value = options.to_json();
    if (!(options.popup != ui::PopupSettings{}))
        options.popup.write(value.get());
    atomic_write(path, json::encode(value.get()));
}
Settings Settings::from_json(json_object *value) {
    if (!value || json_object_get_type(value) != json_type_object)
        throw std::invalid_argument("invalid saved settings");
    constexpr std::array<const char *, 13> names{"brightness",
                                                 "smoothing_ms",
                                                 "tracking_enabled",
                                                 "autostart",
                                                 "pinned",
                                                 "pointer_buttons",
                                                 "steam_shortcuts",
                                                 "automatic_updates",
                                                 "pointer_angle_deg",
                                                 "trackpad_sensitivity_percent",
                                                 "popup_size",
                                                 "popup_position",
                                                 "bindings"};
    json_object_object_foreach(value, key, item) {
        (void)item;
        if (std::none_of(names.begin(), names.end(),
                         [&](const char *name) { return std::string_view(key) == name; }))
            throw std::invalid_argument("invalid saved settings");
    }
    Settings result;
    result.popup = ui::PopupSettings::from_json(value);
    const auto integer = [&](const char *name, int maximum) {
        const auto field = json::find(value, name);
        if (!field || json_object_get_type(field) != json_type_int)
            throw std::invalid_argument(std::string("invalid ") + name);
        return bounded_integer(json::integer(field), name, maximum);
    };
    result.brightness = integer("brightness", 100);
    result.smoothing_ms = integer("smoothing_ms", 150);
    json_object *angle = nullptr;
    if (json_object_object_get_ex(value, "pointer_angle_deg", &angle))
        result.pointer_angle_deg = pointer_angle(json::integer(angle));
    json_object *sensitivity = nullptr;
    if (json_object_object_get_ex(value, "trackpad_sensitivity_percent", &sensitivity))
        result.trackpad_sensitivity_percent = trackpad_sensitivity(json::integer(sensitivity));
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
    json::set(result.get(), "brightness", bounded_integer(brightness, "brightness", 100));
    json::set(result.get(), "smoothing_ms", bounded_integer(smoothing_ms, "smoothing_ms", 150));
    json::set(result.get(), "pointer_angle_deg", pointer_angle(pointer_angle_deg));
    if (trackpad_sensitivity_percent != DefaultTrackpadSensitivity)
        json::set(result.get(), "trackpad_sensitivity_percent",
                  trackpad_sensitivity(trackpad_sensitivity_percent));
    bounded_integer(int(popup.size), "popup_size", int(ui::popup_size_labels.size()) - 1);
    bounded_integer(int(popup.position), "popup_position",
                    int(ui::popup_position_labels.size()) - 1);
    if (popup != ui::PopupSettings{})
        popup.write(result.get());
    json::set(result.get(), "tracking_enabled", tracking_enabled);
    json::set(result.get(), "autostart", autostart);
    json::set(result.get(), "pinned", pinned);
    if (pointer_buttons & ~ButtonMask)
        throw std::invalid_argument("invalid pointer binding");
    json::set(result.get(), "pointer_buttons", uint64_t(pointer_buttons));
    json::set(result.get(), "steam_shortcuts", steam_shortcuts);
    if (!automatic_updates)
        json::set(result.get(), "automatic_updates", false);
    auto legacy = Bindings{};
    if (pointer_buttons)
        legacy[BindingAction::Toggle][0] = pointer_buttons;
    const auto values = effective_bindings();
    if (values != legacy)
        values.write(result.get());
    return result;
}
} // namespace ct
