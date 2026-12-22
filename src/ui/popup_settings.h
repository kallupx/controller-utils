#pragma once
#include "platform/json.h"

namespace ct::ui {
enum class PopupSize { Off = 0, Minimal = 1, Medium = 2, Large = 3 };
enum class PopupPosition { Center = 0, Left = 1, Right = 2 };
inline constexpr std::array popup_size_labels{"Off", "Minimal", "Medium", "Large"};
inline constexpr std::array popup_position_labels{"Center", "Left", "Right"};

struct PopupSettings {
    PopupSize size = PopupSize::Minimal;
    PopupPosition position = PopupPosition::Right;

    bool operator==(const PopupSettings &other) const {
        return size == other.size && position == other.position;
    }
    bool operator!=(const PopupSettings &other) const {
        return !(*this == other);
    }
    static PopupSettings from_json(json_object *object) {
        PopupSettings result;
        const auto read = [&](const char *key, int fallback, size_t count) {
            json_object *value = nullptr;
            if (!json_object_object_get_ex(object, key, &value))
                return fallback;
            const auto index = json::integer(value);
            if (index < 0 || uint64_t(index) >= count)
                throw std::invalid_argument(std::string("invalid ") + key);
            return int(index);
        };
        result.size = PopupSize(read("popup_size", int(result.size), popup_size_labels.size()));
        result.position = PopupPosition(
            read("popup_position", int(result.position), popup_position_labels.size()));
        return result;
    }
    void write(json_object *object) const {
        json::set(object, "popup_size", int(size));
        json::set(object, "popup_position", int(position));
    }
};
} // namespace ct::ui
