#include "bindings.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace ct {
namespace {
bool includes(uint32_t set, uint32_t part) {
    return part && (set & part) == part;
}

constexpr double TapGap = .5, TimingTolerance = 1e-9;

bool short_press(Activation mode) {
    return mode == Activation::Press || mode == Activation::Tap;
}

bool short_hold(Activation mode) {
    return mode == Activation::Realign || mode == Activation::Hold ||
           mode == Activation::CustomHold;
}

bool holds(Activation mode) {
    return short_hold(mode) || mode == Activation::Restart;
}

bool timed_pair(Activation a, Activation b) {
    return a != b && a != Activation::Level && b != Activation::Level &&
           !(short_press(a) && short_press(b)) && !(short_hold(a) && short_hold(b));
}

bool reached(double elapsed, double threshold) {
    return elapsed + TimingTolerance >= threshold;
}
} // namespace

std::optional<BindingMode> binding_mode(std::string_view key) {
    if (key == "press")
        return BindingMode::Press;
    if (key == "double_tap")
        return BindingMode::DoubleTap;
    if (key == "hold")
        return BindingMode::Hold;
    return {};
}

const char *binding_mode_key(BindingMode mode) {
    switch (mode) {
    case BindingMode::Press:
        return "press";
    case BindingMode::DoubleTap:
        return "double_tap";
    case BindingMode::Hold:
        return "hold";
    case BindingMode::Default:
        return "default";
    }
    throw std::invalid_argument("invalid binding mode");
}

BindingMode displayed_mode(Activation activation) {
    if (holds(activation))
        return BindingMode::Hold;
    return activation == Activation::DoubleTap ? BindingMode::DoubleTap : BindingMode::Press;
}

std::string activation_hint(Activation activation, const HoldTimings &timings) {
    if (short_hold(activation))
        return "hold " + hold_duration_hint(timings.short_hold_ms) + ", then release";
    if (activation == Activation::Restart)
        return "hold " + hold_duration_hint(timings.long_hold_ms);
    if (activation == Activation::DoubleTap)
        return "tap twice";
    if (activation == Activation::Tap)
        return "tap";
    return "press";
}

Activation Bindings::activation(BindingAction action, size_t slot) const {
    switch (modes[binding_index(action)][slot]) {
    case BindingMode::Press:
        return Activation::Press;
    case BindingMode::DoubleTap:
        return Activation::DoubleTap;
    case BindingMode::Hold:
        return Activation::CustomHold;
    case BindingMode::Default:
        return BindingDefinitions[binding_index(action)].activation;
    }
    throw std::invalid_argument("invalid binding mode");
}

bool Bindings::configurable(BindingAction action) const {
    return BindingDefinitions[binding_index(action)].activation != Activation::Level;
}

bool Bindings::set_mode(BindingAction action, size_t slot, BindingMode mode) {
    if (slot >= BindingSlots || mode == BindingMode::Default || !configurable(action))
        return false;
    auto &setting = modes[binding_index(action)][slot];
    // Selecting the visible mode again retains the original duration and release semantics.
    if (displayed_mode(activation(action, slot)) != mode)
        setting = mode;
    return true;
}

void Bindings::reset_action(BindingAction action) {
    const auto i = binding_index(action);
    rows[i] = BindingDefinitions[i].defaults;
    modes[i] = {};
}

std::optional<BindingAction> binding_action(std::string_view key) {
    for (size_t i = 0; i < BindingCount; ++i)
        if (key == BindingDefinitions[i].key)
            return BindingAction(i);
    return {};
}

uint32_t binding_mask(json_object *value) {
    const auto n = json::integer(value);
    if (n < 0 || uint64_t(n) > ButtonMask || (uint64_t(n) & ~uint64_t(ButtonMask)))
        throw std::invalid_argument("invalid binding buttons");
    return uint32_t(n);
}

void Bindings::read(json_object *object) {
    if (!object || json_object_get_type(object) != json_type_object)
        throw std::invalid_argument("invalid saved bindings");
    json_object_object_foreach(object, legacy_key, legacy_value) {
        // Migrate earlier Controller Utils binding files as well as pointer_buttons.
        const std::string_view name(legacy_key);
        if (name == "steam" || name == "alignment") {
            const auto mask = binding_mask(legacy_value);
            if (name == "steam")
                for (auto action : {BindingAction::Dashboard, BindingAction::Recenter,
                                    BindingAction::Passthrough})
                    (*this)[action][0] = mask;
            else
                for (auto action : {BindingAction::Realign, BindingAction::Restart})
                    (*this)[action][0] = mask;
        }
    }
    json_object_object_foreach(object, key, value) {
        const std::string_view name(key);
        if (name == "steam" || name == "alignment")
            continue;
        const auto action =
            name == "pointer" ? std::optional(BindingAction::Toggle) : binding_action(name);
        if (!action)
            throw std::invalid_argument("unknown saved binding");
        auto &slots = (*this)[*action];
        auto &methods = modes[binding_index(*action)];
        slots = {};
        methods = {};
        if (json_object_get_type(value) == json_type_int) {
            slots[0] = binding_mask(value);
            continue;
        }
        if (json_object_get_type(value) != json_type_array ||
            json_object_array_length(value) != slots.size())
            throw std::invalid_argument("invalid binding slots");
        for (size_t slot = 0; slot < slots.size(); ++slot) {
            const auto saved = json_object_array_get_idx(value, slot);
            if (json_object_get_type(saved) != json_type_object) {
                slots[slot] = binding_mask(saved);
                continue;
            }
            const auto mode = binding_mode(json::string(json::field(saved, "activation")));
            if (json_object_object_length(saved) != 2 || !mode || !configurable(*action))
                throw std::invalid_argument("invalid binding activation");
            slots[slot] = binding_mask(json::field(saved, "buttons"));
            methods[slot] = *mode;
        }
    }
}

void Bindings::write(json_object *object) const {
    auto values = json_object_new_object();
    for (size_t i = 0; i < BindingCount; ++i) {
        auto slots = json_object_new_array();
        for (size_t slot = 0; slot < BindingSlots; ++slot) {
            const auto mask = rows[i][slot];
            const auto mode = modes[i][slot];
            if (mode == BindingMode::Default) {
                json_object_array_add(slots, json_object_new_int64(mask));
                continue;
            }
            auto entry = json_object_new_object();
            json_object_object_add(entry, "buttons", json_object_new_int64(mask));
            json_object_object_add(entry, "activation",
                                   json_object_new_string(binding_mode_key(mode)));
            json_object_array_add(slots, entry);
        }
        json_object_object_add(values, BindingDefinitions[i].key, slots);
    }
    json_object_object_add(object, "bindings", values);
}

std::string binding_summary(const BindingSlotsForAction &slots) {
    std::string result;
    for (auto mask : slots) {
        if (!mask)
            continue;
        if (!result.empty())
            result += " / ";
        result += binding_label(mask);
    }
    return result.empty() ? "Unbound" : result;
}

bool valid_binding(BindingAction action, uint32_t buttons) {
    const bool system = action == BindingAction::Keyboard ||
                        binding_index(action) >= binding_index(BindingAction::Dashboard);
    return !(buttons & ~ButtonMask) && !(buttons & QuickAccessButton) &&
           (system || !(buttons & SteamButton));
}

bool Bindings::uses(uint32_t buttons) const {
    for (const auto &row : rows)
        for (auto binding : row)
            if (binding & buttons)
                return true;
    return false;
}

std::optional<BindingAction> Bindings::conflict(BindingAction action, size_t slot,
                                                uint32_t buttons) const {
    if (!buttons)
        return {};
    const auto index = binding_index(action);
    for (size_t i = 0; i < BindingCount; ++i)
        for (size_t j = 0; j < BindingSlots; ++j)
            if (rows[i][j] == buttons && (i != index || j != slot) &&
                !timed_pair(activation(BindingAction(i), j), activation(action, slot)))
                return BindingAction(i);
    return {};
}

BindingResult BindingRouter::update(const Bindings &bindings, BindingActions eligible,
                                    uint32_t buttons, double now, bool fresh,
                                    const HoldTimings &timings) {
    BindingResult result;
    buttons &= ButtonMask;
    if (!fresh) {
        reset();
        return result;
    }
    const double short_hold_seconds = timings.short_seconds();
    const double long_hold_seconds = timings.long_seconds();
    const bool reset_all =
        !initialized_ || bindings_ != bindings || now < last_sample_ || now - last_sample_ > .25;
    for (size_t i = 0; i < BindingCount; ++i) {
        if (!reset_all && eligible[i] == eligible_[i])
            continue;
        for (size_t slot = 0; slot < BindingSlots; ++slot) {
            auto &state = presses_[i][slot];
            state = {};
            state.blocked = (buttons & bindings.rows[i][slot]) != 0;
        }
    }
    initialized_ = true;
    bindings_ = bindings;
    eligible_ = eligible;
    last_sample_ = now;

    struct Candidate {
        size_t action;
        uint32_t mask;
        Press *press;
        Activation mode;
        bool down;
    };
    std::array<Candidate, BindingCount * BindingSlots> candidates{};
    size_t count = 0;
    for (size_t i = 0; i < BindingCount; ++i) {
        if (!eligible[i])
            continue;
        for (size_t slot = 0; slot < BindingSlots; ++slot) {
            const auto mask = bindings.rows[i][slot];
            if (mask && (valid_binding(BindingAction(i), mask) ||
                         BindingAction(i) == BindingAction::Toggle))
                candidates[count++] = {i, mask, &presses_[i][slot],
                                       bindings.activation(BindingAction(i), slot),
                                       includes(buttons, mask)};
        }
    }
    const auto active = [&](auto fn) {
        for (size_t i = 0; i < count; ++i)
            fn(candidates[i]);
    };

    // A longer chord wins before any of its pending subsets can run. After an overlapping
    // held action starts a drag, it owns that press until the buttons are released.
    active([&](Candidate &entry) {
        if (!entry.down)
            return;
        active([&](Candidate &other) {
            if (entry.mask != other.mask && includes(entry.mask, other.mask) &&
                other.press->committed && (last_buttons_ & other.mask))
                entry.press->blocked = true;
        });
        const auto mode = entry.mode;
        if ((entry.action == binding_index(BindingAction::Camera) ||
             (entry.mask & SteamButton &&
              (mode == Activation::Tap || holds(mode) || mode == Activation::DoubleTap))) &&
            buttons != entry.mask) {
            *entry.press = {};
            entry.press->blocked = true;
        }
    });
    active([&](Candidate &entry) {
        if (!entry.down || entry.press->blocked)
            return;
        active([&](Candidate &other) {
            const bool larger = entry.mask != other.mask && includes(entry.mask, other.mask);
            const bool legacy_duplicate = entry.mask == other.mask && entry.action < other.action &&
                                          !timed_pair(entry.mode, other.mode);
            if (larger || legacy_duplicate) {
                *other.press = {};
                other.press->blocked = true;
            }
        });
    });

    // Take a snapshot before processing releases. The long hold must win
    // even if its threshold is crossed between the final down report and release.
    std::array<uint32_t, BindingCount * BindingSlots> long_winners{};
    size_t long_count = 0;
    active([&](Candidate &entry) {
        if (entry.mode == Activation::Restart && !entry.press->blocked && entry.press->since &&
            reached(now - *entry.press->since, long_hold_seconds))
            long_winners[long_count++] = entry.mask;
    });
    active([&](Candidate &entry) {
        auto &state = *entry.press;
        if (state.blocked) {
            if (!(entry.mask & buttons))
                state = {};
            return;
        }
        const auto mode = entry.mode;
        bool supersets = false, double_tap = false, has_short_hold = false, has_long_hold = false;
        active([&](Candidate &other) {
            supersets |= entry.mask != other.mask && includes(other.mask, entry.mask);
            if (other.mask == entry.mask) {
                double_tap |= other.mode == Activation::DoubleTap;
                has_short_hold |= short_hold(other.mode);
                has_long_hold |= other.mode == Activation::Restart;
            }
        });
        const bool wait_for_release = supersets || double_tap || has_short_hold || has_long_hold;
        const bool limited_hold = mode == Activation::Hold || (entry.mask & SteamButton);
        const bool long_won = std::find(long_winners.begin(), long_winners.begin() + long_count,
                                        entry.mask) != long_winners.begin() + long_count;
        const auto fire = [&] { result.fired.set(entry.action); };
        if (state.tap && now - *state.tap > TapGap + TimingTolerance) {
            if (short_press(mode) && !state.since)
                fire();
            state.tap.reset();
        }
        const auto hold_level = [&] {
            result.held.set(entry.action);
            if (entry.action == binding_index(BindingAction::Select))
                result.click |= entry.mask;
            if (entry.action == binding_index(BindingAction::Secondary))
                result.secondary |= entry.mask;
        };
        if (entry.down) {
            if (!state.since) {
                state.since = now;
                state.second = state.tap.has_value();
                state.committed = false;
            }
            const double held = now - *state.since;
            if (mode == Activation::Level && (!supersets || reached(held, .18))) {
                hold_level();
                state.committed = true;
            }
            if (!state.committed && ((mode == Activation::Press && !wait_for_release) ||
                                     (mode == Activation::Restart && long_won))) {
                fire();
                state.committed = true;
            }
            if (holds(mode) && !long_won) {
                const auto action = BindingAction(entry.action);
                if (action == BindingAction::Realign &&
                    !(has_long_hold && reached(held, short_hold_seconds)))
                    result.realign = std::clamp(held / short_hold_seconds, 0., 1.);
                if (action == BindingAction::Restart &&
                    (mode != Activation::Restart || !has_short_hold ||
                     reached(held, short_hold_seconds))) {
                    result.restart_on_release = short_hold(mode);
                    const double progress =
                        mode == Activation::Restart
                            ? (has_short_hold ? (held - short_hold_seconds) /
                                                    (long_hold_seconds - short_hold_seconds)
                                              : held / long_hold_seconds)
                            : held / short_hold_seconds;
                    result.restart = std::clamp(progress, 0., 1.);
                }
                if (action == BindingAction::Recenter && reached(held, short_hold_seconds * .5) &&
                    (!limited_hold || !reached(held, 4)))
                    result.recenter = std::min(held / short_hold_seconds, 1.);
            }
            return;
        }
        if (state.pulse) {
            if (now < *state.pulse)
                hold_level();
            else
                state.pulse.reset();
        }
        if (!state.since)
            return;
        const double held = now - *state.since;
        if (mode == Activation::Level && (!state.committed || held < .012)) {
            hold_level();
            state.pulse = now + .025;
        }
        if (mode == Activation::Restart && long_won && !state.committed)
            fire();
        if (short_hold(mode) && reached(held, short_hold_seconds) && !long_won &&
            (!limited_hold || !reached(held, 4)))
            fire();
        if (short_press(mode) || mode == Activation::DoubleTap) {
            const double limit =
                mode == Activation::Press && !double_tap && !has_short_hold
                    ? (has_long_hold ? long_hold_seconds : std::numeric_limits<double>::infinity())
                    : short_hold_seconds;
            if (!state.committed && !long_won && !reached(held, limit)) {
                if (state.second) {
                    if (mode == Activation::DoubleTap)
                        fire();
                    state.tap.reset();
                } else if (short_press(mode) && !double_tap)
                    fire();
                else
                    state.tap = now;
            } else {
                state.tap.reset();
            }
        }
        state.since.reset();
        state.committed = false;
    });
    last_buttons_ = buttons;
    return result;
}
} // namespace ct
