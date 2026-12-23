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
struct Mode {
    std::string_view key;
    Activation activation;
};
constexpr std::array<Mode, 4> modes{{
    {"default", Activation::Press},
    {"press", Activation::Press},
    {"double_tap", Activation::DoubleTap},
    {"hold", Activation::CustomHold},
}};

const Mode &mode_info(BindingMode mode) {
    if (size_t(mode) >= modes.size())
        throw std::invalid_argument("invalid binding mode");
    return modes[size_t(mode)];
}
} // namespace

std::optional<BindingMode> binding_mode(std::string_view key) {
    for (size_t i = 1; i < modes.size(); ++i)
        if (modes[i].key == key)
            return BindingMode(i);
    return {};
}

const char *binding_mode_key(BindingMode mode) {
    return mode_info(mode).key.data();
}

BindingMode displayed_mode(Activation activation) {
    return holds(activation)                     ? BindingMode::Hold
           : activation == Activation::DoubleTap ? BindingMode::DoubleTap
                                                 : BindingMode::Press;
}

std::string activation_hint(Activation activation, const HoldTimings &timings) {
    if (short_hold(activation))
        return "hold " + hold_duration_hint(timings.short_hold_ms) + ", then release";
    switch (activation) {
    case Activation::Restart:
        return "hold " + hold_duration_hint(timings.long_hold_ms);
    case Activation::DoubleTap:
        return "tap twice";
    case Activation::Tap:
        return "tap";
    default:
        return "press";
    }
}

Activation Bindings::activation(BindingAction action, size_t slot) const {
    const auto index = binding_index(action);
    const auto mode = modes[index][slot];
    return mode == BindingMode::Default ? BindingDefinitions[index].activation
                                        : mode_info(mode).activation;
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
    json::Value values(json_object_new_object());
    for (size_t i = 0; i < BindingCount; ++i) {
        json::Value slots(json_object_new_array_ext(BindingSlots));
        for (size_t slot = 0; slot < BindingSlots; ++slot) {
            const auto mask = rows[i][slot];
            const auto mode = modes[i][slot];
            if (mask & ~ButtonMask)
                throw std::invalid_argument("invalid binding buttons");
            if (mode == BindingMode::Default) {
                json_object_array_add(slots.get(), json_object_new_int64(mask));
                continue;
            }
            if (!configurable(BindingAction(i)))
                throw std::invalid_argument("invalid binding activation");
            json::Value entry(json_object_new_object());
            json::set(entry.get(), "buttons", uint64_t(mask));
            json::set(entry.get(), "activation", binding_mode_key(mode));
            json_object_array_add(slots.get(), entry.release());
        }
        json::set(values.get(), BindingDefinitions[i].key, std::move(slots));
    }
    json::set(object, "bindings", std::move(values));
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

void BindingRouter::configure() {
    count_ = 0;
    for (size_t i = 0; i < BindingCount; ++i) {
        if (!eligible_[i])
            continue;
        for (size_t slot = 0; slot < BindingSlots; ++slot) {
            const auto mask = bindings_.rows[i][slot];
            const auto action = BindingAction(i);
            if (mask && (valid_binding(action, mask) || action == BindingAction::Toggle))
                candidates_[count_++] = {i, i * BindingSlots + slot, mask,
                                         bindings_.activation(action, slot)};
        }
    }
    for (size_t i = 0; i < count_; ++i) {
        auto &entry = candidates_[i];
        for (size_t j = 0; j < count_; ++j) {
            const auto &other = candidates_[j];
            const auto bit = uint64_t(1) << j;
            if (entry.mask == other.mask) {
                entry.double_tap |= other.mode == Activation::DoubleTap;
                entry.has_short_hold |= short_hold(other.mode);
                if (other.mode == Activation::Restart)
                    entry.long_holds |= bit;
                if (entry.action < other.action && !timed_pair(entry.mode, other.mode))
                    entry.suppressed |= bit;
            } else if (includes(entry.mask, other.mask)) {
                entry.subsets |= bit;
                entry.suppressed |= bit;
            } else if (includes(other.mask, entry.mask)) {
                entry.supersets = true;
            }
        }
        const auto mode = entry.mode;
        entry.exact = entry.action == binding_index(BindingAction::Camera) ||
                      ((entry.mask & SteamButton) &&
                       (mode == Activation::Tap || holds(mode) || mode == Activation::DoubleTap));
        entry.limited_hold = mode == Activation::Hold || (entry.mask & SteamButton);
        entry.wait_for_release =
            entry.supersets || entry.double_tap || entry.has_short_hold || entry.long_holds;
    }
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
    const bool bindings_changed = bindings_ != bindings;
    const bool eligibility_changed = eligible_ != eligible;
    const bool reset_all =
        !initialized_ || bindings_changed || now < last_sample_ || now - last_sample_ > .25;
    if (reset_all || eligibility_changed) {
        for (size_t i = 0; i < BindingCount; ++i) {
            if (!reset_all && eligible[i] == eligible_[i])
                continue;
            for (size_t slot = 0; slot < BindingSlots; ++slot)
                presses_[i * BindingSlots + slot] = {
                    {}, {}, {}, bool(buttons & bindings.rows[i][slot])};
        }
        if (reset_all)
            active_count_ = 0;
    }
    if (bindings_changed)
        bindings_ = bindings;
    if (bindings_changed || eligibility_changed) {
        eligible_ = eligible;
        configure();
    }
    initialized_ = true;
    last_sample_ = now;
    if (!buttons && !active_count_) {
        last_buttons_ = 0;
        return result;
    }

    const auto press = [&](const Candidate &entry) -> Press & { return presses_[entry.slot]; };
    const auto each = [&](uint64_t slots, auto fn) {
        while (slots) {
            const auto i = size_t(__builtin_ctzll(slots));
            fn(candidates_[i]);
            slots &= slots - 1;
        }
    };
    uint64_t down = 0, committed = 0;
    for (size_t i = 0; i < count_; ++i) {
        const auto &entry = candidates_[i];
        if (includes(buttons, entry.mask))
            down |= uint64_t(1) << i;
        if (press(entry).committed && (last_buttons_ & entry.mask))
            committed |= uint64_t(1) << i;
    }
    // A longer chord wins before any of its pending subsets can run. After an overlapping
    // held action starts a drag, it owns that press until the buttons are released.
    each(down, [&](const Candidate &entry) {
        auto &state = press(entry);
        if (entry.subsets & committed)
            state.blocked = true;
        if (entry.exact && buttons != entry.mask) {
            state = {{}, {}, {}, true};
            committed &= ~(uint64_t(1) << (&entry - candidates_.data()));
        }
    });
    each(down, [&](const Candidate &entry) {
        if (!press(entry).blocked)
            each(entry.suppressed,
                 [&](const Candidate &other) { press(other) = {{}, {}, {}, true}; });
    });

    // A long hold can win between the final down report and release.
    uint64_t long_winners = 0;
    for (size_t i = 0; i < count_; ++i) {
        const auto &entry = candidates_[i];
        const auto &state = press(entry);
        if (entry.mode == Activation::Restart && !state.blocked && state.since &&
            reached(now - *state.since, long_hold_seconds))
            long_winners |= uint64_t(1) << i;
    }
    const auto update_press = [&](const Candidate &entry, bool is_down) {
        auto &state = press(entry);
        if (state.blocked) {
            if (!(entry.mask & buttons))
                state = {};
            return;
        }
        const auto mode = entry.mode;
        const bool long_won = (entry.long_holds & long_winners) != 0;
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
        if (is_down) {
            if (!state.since) {
                state.since = now;
                state.second = state.tap.has_value();
                state.committed = false;
            }
            const double held = now - *state.since;
            if (mode == Activation::Level && (!entry.supersets || reached(held, .18))) {
                hold_level();
                state.committed = true;
            }
            if (!state.committed && ((mode == Activation::Press && !entry.wait_for_release) ||
                                     (mode == Activation::Restart && long_won))) {
                fire();
                state.committed = true;
            }
            if (holds(mode) && !long_won) {
                const auto action = BindingAction(entry.action);
                if (action == BindingAction::Realign &&
                    !(entry.long_holds && reached(held, short_hold_seconds)))
                    result.realign = std::clamp(held / short_hold_seconds, 0., 1.);
                if (action == BindingAction::Restart &&
                    (mode != Activation::Restart || !entry.has_short_hold ||
                     reached(held, short_hold_seconds))) {
                    result.restart_on_release = short_hold(mode);
                    const double progress =
                        mode == Activation::Restart
                            ? (entry.has_short_hold ? (held - short_hold_seconds) /
                                                          (long_hold_seconds - short_hold_seconds)
                                                    : held / long_hold_seconds)
                            : held / short_hold_seconds;
                    result.restart = std::clamp(progress, 0., 1.);
                }
                if (action == BindingAction::Recenter && reached(held, short_hold_seconds * .5) &&
                    (!entry.limited_hold || !reached(held, 4)))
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
            (!entry.limited_hold || !reached(held, 4)))
            fire();
        if (short_press(mode) || mode == Activation::DoubleTap) {
            const double limit =
                mode == Activation::Press && !entry.double_tap && !entry.has_short_hold
                    ? (entry.long_holds ? long_hold_seconds
                                        : std::numeric_limits<double>::infinity())
                    : short_hold_seconds;
            if (!state.committed && !long_won && !reached(held, limit)) {
                if (state.second) {
                    if (mode == Activation::DoubleTap)
                        fire();
                    state.tap.reset();
                } else if (short_press(mode) && !entry.double_tap)
                    fire();
                else
                    state.tap = now;
            } else {
                state.tap.reset();
            }
        }
        state.since.reset();
        state.committed = false;
    };
    active_count_ = 0;
    for (size_t i = 0; i < count_; ++i) {
        const auto &entry = candidates_[i];
        update_press(entry, (down & (uint64_t(1) << i)) != 0);
        const auto &state = press(entry);
        active_count_ += state.blocked || state.since || state.tap || state.pulse;
    }
    last_buttons_ = buttons;
    return result;
}
} // namespace ct
