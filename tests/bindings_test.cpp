#include "app/settings.h"
#include "interaction/bindings.h"
#include <cassert>

namespace {
using namespace ct;
using Action = BindingAction;

struct Route {
    Bindings values;
    BindingActions eligible;
    BindingRouter router;
    HoldTimings timings;
    double time = 10;
    Route() {
        eligible.set();
    }
    BindingResult frame(uint32_t buttons, double after = .01, bool fresh = true) {
        time += after;
        return router.update(values, eligible, buttons, time, fresh, timings);
    }
    void only(std::initializer_list<Action> actions) {
        eligible.reset();
        for (auto action : actions)
            eligible.set(binding_index(action));
    }
    void keep(uint32_t buttons, double duration) {
        while (duration > .20) {
            assert(frame(buttons, .20).fired.none());
            duration -= .20;
        }
        if (duration > 0)
            assert(frame(buttons, duration).fired.none());
    }
};

bool fired(const BindingResult &result, Action action) {
    return result.fired[binding_index(action)];
}
bool held(const BindingResult &result, Action action) {
    return result.held[binding_index(action)];
}
} // namespace

int main() {
    const auto legacy = json::parse(
        R"({"brightness":100,"smoothing_ms":20,"pointer_buttons":131200,"steam_shortcuts":false})");
    const auto migrated = Settings::from_json(legacy.get());
    assert(migrated.effective_bindings()[Action::Toggle][0] == 0x20080);
    assert(!migrated.steam_shortcuts);
    assert(migrated.effective_bindings()[Action::Keyboard][0] == 0x10004);
    auto saved = migrated;
    auto values = migrated.effective_bindings();
    values[Action::Toggle] = {0, 0x100, 0};
    values[Action::Secondary] = {};
    saved.set_bindings(values);
    assert(Settings::from_json(saved.to_json().get()).effective_bindings() == values);
    values[Action::Toggle] = {};
    saved.set_bindings(values);
    assert(Settings::from_json(saved.to_json().get()).effective_bindings() == values);
    assert(!values.conflict(Action::Restart, 0, 0x4040));
    assert(!values.conflict(Action::Dashboard, 0, SteamButton));
    assert(values.conflict(Action::Toggle, 0, 2) == Action::Back);
    {
        const auto older = json::parse(R"({"brightness":100,"smoothing_ms":20,
            "bindings":{"realign":[16448,1,0],"restart":[16448,0,0],"passthrough":[65536,0,0]}})");
        auto preferences = Settings::from_json(older.get());
        auto slots = preferences.effective_bindings();
        assert(slots.activation(Action::Realign, 1) == Activation::Realign);
        assert(slots.activation(Action::Restart, 0) == Activation::Restart);
        assert(slots.activation(Action::Passthrough, 0) == Activation::DoubleTap);
        assert(slots.set_mode(Action::Restart, 0, BindingMode::Hold));
        assert(slots.activation(Action::Restart, 0) == Activation::Restart);
        assert(slots.set_mode(Action::Restart, 0, BindingMode::Press));
        assert(slots.set_mode(Action::Restart, 0, BindingMode::Hold));
        assert(slots.activation(Action::Restart, 0) == Activation::CustomHold);
        assert(slots.conflict(Action::Restart, 0, 0x4040) == Action::Realign);
        assert(slots.set_mode(Action::Realign, 1, BindingMode::DoubleTap));
        assert(slots.set_mode(Action::Passthrough, 2, BindingMode::Press)); // An unbound slot
        preferences.set_bindings(slots);
        assert(Settings::from_json(preferences.to_json().get()).effective_bindings() == slots);
        assert(!slots.set_mode(Action::Select, 0, BindingMode::DoubleTap));
        slots.reset_action(Action::Restart);
        assert(slots.activation(Action::Restart, 0) == Activation::Restart);
    }
    assert(!valid_binding(Action::Select, QuickAccessButton));
    assert(!valid_binding(Action::Select, SteamButton));
    assert(valid_binding(Action::Keyboard, SteamButton | 4));

    {
        BindingCapture capture(0);
        assert(!capture.update(1, .01));
        assert(!capture.update(0, .02));
        assert(!capture.update(1, .03));
        assert(capture.update(2, .04) == 1); // No two-button chord existed.
    }
    for (uint32_t first : {1u, 2u}) {
        BindingCapture capture(0);
        assert(!capture.update(0, .01));
        assert(!capture.update(first, .02));
        assert(!capture.update(3, .04));
        assert(capture.update(first, .24) == 3);
    }
    assert(BindingCapture(0).update(std::nullopt, 11) == 0);

    for (uint32_t first : {0x80u, 0x40000u}) {
        Route scoped;
        scoped.values[Action::Keyboard][0] = 0x40080;
        scoped.frame(0);
        assert(scoped.frame(first).fired.none());
        auto combo = scoped.frame(0x40080);
        assert(fired(combo, Action::Keyboard) && !fired(combo, Action::Toggle));
        assert(scoped.frame(0x40080).fired.none());
        assert(scoped.frame(0x80).fired.none());
        assert(scoped.frame(0).fired.none());
        scoped.frame(0x80);
        assert(fired(scoped.frame(0), Action::Toggle));
    }
    {
        Route scoped;
        scoped.frame(0);
        assert(fired(scoped.frame(0x80), Action::Toggle));
        assert(scoped.frame(0x80, .01, false).fired.none());
        assert(scoped.frame(0x80).fired.none());
        assert(scoped.frame(0).fired.none());
        assert(fired(scoped.frame(0x80), Action::Toggle));
        scoped.eligible.reset();
        assert(scoped.frame(0x80).fired.none());
        scoped.eligible.set();
        assert(scoped.frame(0x80).fired.none());
        scoped.frame(0);
        assert(fired(scoped.frame(0x80), Action::Toggle));
    }
    for (const bool double_tap : {false, true}) {
        Route scoped;
        constexpr uint32_t Chord = 1u | 0x100u;
        scoped.only({Action::Toggle, Action::Camera, Action::Keyboard});
        scoped.values[Action::Toggle][0] = Chord;
        scoped.values[Action::Camera][0] = Chord;
        scoped.values[Action::Keyboard][0] = Chord;
        assert(scoped.values.set_mode(Action::Camera, 0, BindingMode::DoubleTap));
        assert(scoped.values.set_mode(Action::Keyboard, 0, BindingMode::Hold));
        assert(!scoped.values.conflict(Action::Toggle, 0, Chord));
        assert(!scoped.values.conflict(Action::Camera, 0, Chord));
        scoped.frame(0);
        const uint32_t first = double_tap ? 1u : 0x100u;
        assert(scoped.frame(first).fired.none());
        assert(scoped.frame(Chord).fired.none());
        assert(scoped.frame(0).fired.none());
        scoped.keep(0, .4);
        if (double_tap) {
            assert(scoped.frame(first, .09).fired.none());
            assert(scoped.frame(Chord, .01).fired.none()); // Exactly in the window.
            assert(scoped.frame(0).fired == BindingActions{}.set(binding_index(Action::Camera)));
        } else {
            auto single = scoped.frame(0, .11);
            assert(single.fired == BindingActions{}.set(binding_index(Action::Toggle)));
        }
        scoped.keep(0, .6);
        assert(scoped.frame(Chord).fired.none());
        scoped.keep(Chord, .9);
        auto hold = scoped.frame(0, .1);
        assert(hold.fired == BindingActions{}.set(binding_index(Action::Keyboard)));
        scoped.keep(0, .6);

        assert(scoped.frame(Chord).fired.none());
        assert(scoped.frame(0).fired.none());
        assert(scoped.frame(Chord, .1).fired.none());
        scoped.keep(Chord, 1.1); // Second short tap became a hold. Drop the pending single.
        assert(scoped.frame(0).fired == BindingActions{}.set(binding_index(Action::Keyboard)));
        scoped.keep(0, .6);

        assert(scoped.frame(Chord).fired.none());
        assert(scoped.frame(0).fired.none());
        assert(scoped.frame(0, .1, false).fired.none()); // Focus loss cancels a pending tap.
        scoped.keep(0, .6);
    }
    {
        Route scoped;
        scoped.only({Action::Screenshot});
        scoped.values[Action::Screenshot] = {1, 0x80 | 0x100, 8};
        assert(scoped.values.set_mode(Action::Screenshot, 1, BindingMode::DoubleTap));
        assert(scoped.values.set_mode(Action::Screenshot, 2, BindingMode::Hold));
        scoped.frame(0);
        assert(fired(scoped.frame(1), Action::Screenshot)); // No delay from another slot's mode.
        scoped.frame(0);
        scoped.frame(8);
        scoped.keep(8, .89);
        assert(scoped.frame(0, .10).fired.none());
        scoped.frame(8);
        scoped.keep(8, .9);
        assert(fired(scoped.frame(0, .1), Action::Screenshot));
        scoped.frame(8);
        scoped.keep(8, .8);
        assert(scoped.frame(8, .01, false).fired.none());
        scoped.keep(8, 1);
        assert(scoped.frame(0).fired.none());
    }
    {
        Route scoped;
        constexpr uint32_t Press = 0x4040;
        scoped.frame(0);
        scoped.frame(Press);
        scoped.keep(Press, 4.99);
        auto exact = scoped.frame(0, .01);
        assert(exact.fired == BindingActions{}.set(binding_index(Action::Restart)));
    }
    {
        Route scoped;
        scoped.only({Action::Dashboard, Action::Recenter, Action::Passthrough});
        scoped.frame(0);
        scoped.frame(SteamButton);
        assert(scoped.frame(0).fired.none());
        scoped.keep(0, .4);
        assert(fired(scoped.frame(0, .11), Action::Dashboard));
        scoped.frame(SteamButton);
        scoped.frame(0);
        scoped.frame(SteamButton);
        assert(scoped.frame(0).fired == BindingActions{}.set(binding_index(Action::Passthrough)));
        scoped.keep(0, .6);
        scoped.frame(SteamButton);
        scoped.keep(SteamButton, 4);
        assert(scoped.frame(0).fired.none()); // Leave an overlong reserved Steam hold alone.
        scoped.keep(0, .6);
    }
    for (bool long_hold : {false, true}) {
        Route scoped;
        scoped.frame(0);
        scoped.frame(0x4040);
        int restarts = 0;
        for (int i = 0; i < (long_hold ? 55 : 15); ++i) {
            const auto update = scoped.frame(0x4040, .1);
            restarts += int(fired(update, Action::Restart));
            assert(!fired(update, Action::Realign));
        }
        assert(restarts == int(long_hold));
        assert(fired(scoped.frame(0), Action::Realign) == !long_hold);
    }
    for (bool long_hold : {false, true}) {
        Route scoped;
        scoped.timings = {500, 1500};
        scoped.frame(0);
        scoped.frame(0x4040);
        int restarts = 0;
        for (int i = 0; i < (long_hold ? 15 : 13); ++i) {
            const auto update = scoped.frame(0x4040, .1);
            restarts += int(fired(update, Action::Restart));
            assert(!fired(update, Action::Realign));
        }
        assert(restarts == int(long_hold));
        assert(fired(scoped.frame(0, .1), Action::Realign) == !long_hold);
    }
    {
        Route scoped;
        scoped.timings = {500, 1500};
        scoped.only({Action::Recenter});
        scoped.frame(0);
        scoped.frame(SteamButton);
        scoped.keep(SteamButton, .39);
        auto progress = scoped.frame(SteamButton, .01);
        assert(!progress.recenter || *progress.recenter < 1);
        auto released = scoped.frame(0, .11);
        assert(fired(released, Action::Recenter));
    }
    assert(valid_short_hold(MinShortHoldMs) && valid_short_hold(MaxShortHoldMs));
    assert(!valid_short_hold(MinShortHoldMs - ShortHoldStepMs));
    assert(!valid_short_hold(MinShortHoldMs + 1));
    assert(!valid_short_hold(MaxShortHoldMs + ShortHoldStepMs));
    assert(valid_long_hold(MinLongHoldMs) && valid_long_hold(MaxLongHoldMs));
    assert(!valid_long_hold(MinLongHoldMs - LongHoldStepMs));
    assert(!valid_long_hold(MinLongHoldMs + 1));
    assert(!valid_long_hold(MaxLongHoldMs + LongHoldStepMs));
    assert(valid_hold_durations(500, 1500));
    assert(!valid_hold_durations(1500, 1500));
    assert(!valid_hold_durations(1500, 500));
    assert(hold_duration_seconds(200) == "0.2" && hold_duration_seconds(1000) == "1" &&
           hold_duration_seconds(1250) == "1.25");
    assert(hold_duration_hint(1000) == "1 second" && hold_duration_hint(1500) == "1.5 seconds");
    assert(activation_hint(Activation::Realign) == "hold 1 second, then release");
    assert(activation_hint(Activation::Restart) == "hold 5 seconds");
    assert(activation_hint(Activation::Realign, {500, 1500}) == "hold 0.5 seconds, then release");
    assert(activation_hint(Activation::Hold, {500, 1500}) == "hold 0.5 seconds, then release");
    assert(activation_hint(Activation::Restart, {500, 1500}) == "hold 1.5 seconds");
    {
        constexpr uint32_t camera = SteamButton | CameraSwitchButton;
        Route scoped;
        scoped.frame(0);
        assert(!fired(scoped.frame(camera | 1), Action::Camera));
        assert(!fired(scoped.frame(camera), Action::Camera));
        scoped.frame(0);
        assert(fired(scoped.frame(camera), Action::Camera));
        assert(scoped.frame(0).fired.none());
        scoped.eligible.reset(binding_index(Action::Passthrough));
        scoped.frame(SteamButton);
        assert(fired(scoped.frame(0), Action::Dashboard));
        assert(fired(scoped.frame(SteamButton | 4), Action::Keyboard));
    }
    {
        Route scoped;
        scoped.frame(0);
        assert(held(scoped.frame(0x800000), Action::Select));
        assert(!held(scoped.frame(0, .03), Action::Select));
        assert(held(scoped.frame(0x400000), Action::Select));
        scoped.frame(0);
        assert(held(scoped.frame(0x200, .19), Action::Select) ==
               false); // R1 can start a Steam chord.
        assert(fired(scoped.frame(0x10200), Action::Screenshot));
        assert(!held(scoped.frame(0x200), Action::Select));
        assert(!held(scoped.frame(0), Action::Select));
        assert(held(scoped.frame(0x20), Action::Secondary));
        scoped.frame(0);
        assert(held(scoped.frame(0x4000000), Action::Secondary));
        scoped.frame(0);
        assert(held(scoped.frame(2), Action::Back));
        assert(!held(scoped.frame(0, .03), Action::Back));
    }
}
