#pragma once
#include "gestures.h"
#include "platform/json.h"
#include <array>
#include <bitset>
#include <string_view>

namespace ct {
enum class BindingAction {
    Realign,
    Restart,
    Toggle,
    Select,
    Secondary,
    Back,
    Keyboard,
    Dashboard,
    Recenter,
    Passthrough,
    Screenshot,
    Camera,
    Count
};
enum class Activation { Press, Level, Realign, Restart, Tap, Hold, DoubleTap, CustomHold };
enum class BindingMode { Default, Press, DoubleTap, Hold };

inline constexpr std::array binding_mode_labels{"Press", "Double tap", "Hold"};
std::optional<BindingMode> binding_mode(std::string_view key);
const char *binding_mode_key(BindingMode mode);
const char *activation_hint(Activation activation);
BindingMode displayed_mode(Activation activation);

struct BindingDefinition {
    const char *key, *label, *hint;
    Activation activation;
    std::array<uint32_t, 3> defaults;
};

inline constexpr uint32_t SteamButton = 0x10000, QuickAccessButton = 0x10;
inline constexpr std::array BindingDefinitions{
    BindingDefinition{
        "realign", "Realign", "Hold 1 second, then release.", Activation::Realign, {0x4040}},
    BindingDefinition{
        "restart", "Restart tracking", "Hold for 5 seconds.", Activation::Restart, {0x4040}},
    BindingDefinition{"ui_control",
                      "Toggle UI control",
                      "Press to turn aiming and the pad cursor on or off.",
                      Activation::Press,
                      {0x80}},
    BindingDefinition{"select",
                      "Click",
                      "Press to click. Hold to drag.",
                      Activation::Level,
                      {0x800000, 0x400000, 0x200}},
    BindingDefinition{"secondary",
                      "Right-click",
                      "Press for a secondary click.",
                      Activation::Level,
                      {0x8000000, 0x4000000, 0x20}},
    BindingDefinition{"back", "Back", "Press to go back in Steam.", Activation::Level, {2}},
    BindingDefinition{"keyboard",
                      "Open keyboard",
                      "Press to open the focused window's keyboard.",
                      Activation::Press,
                      {SteamButton | 4}},
    BindingDefinition{
        "dashboard", "Steam dashboard", "Tap to open or close.", Activation::Tap, {SteamButton}},
    BindingDefinition{"recenter",
                      "Recenter SteamVR",
                      "Hold 1 second, then release.",
                      Activation::Hold,
                      {SteamButton}},
    BindingDefinition{"passthrough",
                      "Passthrough",
                      "Tap twice to toggle passthrough.",
                      Activation::DoubleTap,
                      {SteamButton}},
    BindingDefinition{"screenshot",
                      "Screenshot",
                      "Press to take a screenshot.",
                      Activation::Press,
                      {SteamButton | 0x200}},
    BindingDefinition{"camera_switch",
                      "Passthrough camera",
                      "Press to switch color and infrared views.",
                      Activation::Press,
                      {SteamButton | CameraSwitchButton}}};

constexpr size_t binding_index(BindingAction action) {
    return static_cast<size_t>(action);
}
inline constexpr size_t BindingCount = BindingDefinitions.size();
static_assert(BindingCount == binding_index(BindingAction::Count));
inline constexpr size_t BindingSlots = 3;
using BindingSlotsForAction = std::array<uint32_t, BindingSlots>;
using BindingActions = std::bitset<BindingCount>;

struct Bindings {
    std::array<BindingSlotsForAction, BindingCount> rows = [] {
        std::array<BindingSlotsForAction, BindingCount> defaults{};
        for (size_t i = 0; i < defaults.size(); ++i)
            defaults[i] = BindingDefinitions[i].defaults;
        return defaults;
    }();
    std::array<std::array<BindingMode, BindingSlots>, BindingCount> modes{};
    Activation activation(BindingAction action, size_t slot) const;
    bool configurable(BindingAction action) const;
    bool set_mode(BindingAction action, size_t slot, BindingMode mode);
    void reset_action(BindingAction action);
    const auto &operator[](BindingAction action) const {
        return rows[binding_index(action)];
    }
    auto &operator[](BindingAction action) {
        return rows[binding_index(action)];
    }
    bool operator==(const Bindings &other) const {
        return rows == other.rows && modes == other.modes;
    }
    bool operator!=(const Bindings &other) const {
        return !(*this == other);
    }
    void read(json_object *object);
    void write(json_object *object) const;
    std::optional<BindingAction> conflict(BindingAction action, size_t slot,
                                          uint32_t buttons) const;
    bool uses(uint32_t buttons) const;
};

bool valid_binding(BindingAction action, uint32_t buttons);
std::optional<BindingAction> binding_action(std::string_view key);
uint32_t binding_mask(json_object *value);
std::string binding_summary(const BindingSlotsForAction &slots);

struct BindingResult {
    BindingActions fired, held;
    std::optional<double> realign, restart, recenter;
    uint32_t click = 0, secondary = 0;
    bool restart_on_release = false;
};

// One arbiter sees all eligible actions, including held navigation actions.
class BindingRouter {
    struct Press {
        std::optional<double> since, tap, pulse;
        bool blocked = false, committed = false, second = false;
    };
    static constexpr size_t SlotCount = BindingCount * BindingSlots;
    static_assert(SlotCount <= 64);
    struct Candidate {
        size_t action, slot;
        uint32_t mask;
        Activation mode;
        uint64_t subsets = 0, suppressed = 0, long_holds = 0;
        bool supersets = false, double_tap = false, has_short_hold = false;
    };
    std::array<std::array<Press, BindingSlots>, BindingCount> presses_{};
    std::array<Candidate, SlotCount> candidates_{};
    size_t count_ = 0, active_count_ = 0;
    void configure();
    Bindings bindings_;
    BindingActions eligible_;
    double last_sample_ = 0;
    uint32_t last_buttons_ = 0;
    bool initialized_ = false;

  public:
    BindingResult update(const Bindings &bindings, BindingActions eligible, uint32_t buttons,
                         double now, bool fresh);
    void reset() {
        initialized_ = false;
    }
};
} // namespace ct
