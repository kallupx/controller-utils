#include "dashboard.h"
#include "vr.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>
#include <fontconfig/fontconfig.h>

namespace ct::ui {
namespace {
constexpr std::array action_names{
    "toggle",        "recenter",        "acquire",       "smoothing_down", "smoothing_up",
    "input_toggle",  "steam_shortcuts", "autostart",     "pinned",         "automatic_updates",
    "check_updates", "apply_update",    "debug_logging", "save_debug_log", "quit"};
static_assert(action_names.size() == size_t(Control::Quit) - size_t(Control::Toggle) + 1);

template <class T, class U> void sync(bool &dirty, T &current, const U &next) {
    dirty |= !(current == next);
    current = next;
}

using D = Dashboard;
constexpr D::Button control(Tab page, Control action, int row, const char *label,
                            int x = D::popup_x, int w = D::picker_width, D::Kind kind = D::Action) {
    return {x, row + D::control_top, w, D::control_height, page, kind, action, label};
}
constexpr D::Button switch_row(Tab page, Control action, int y, const char *title,
                               const char *description, bool Dashboard::*value = nullptr) {
    return {D::content_x, y,     D::content_width, D::card_height, page, D::Switch,
            action,       title, description,      value};
}
constexpr D::Button navigation(Tab tab) {
    const auto index = size_t(tab);
    return {16,
            140 + 72 * int(index),
            224,
            64,
            Tab::Fixed,
            D::Navigation,
            Control(size_t(Control::TrackingTab) + index),
            D::pages[index].title};
}

bool contains(const Dashboard::Button &button, int top, float x, float y) {
    return x >= button.x && x < button.x + button.w && y >= top && y < top + button.h;
}
} // namespace

constexpr Dashboard::Button Dashboard::buttons[]{
    switch_row(Tab::Tracking, Control::Toggle, second_row, "Enable tracking", "",
               &Dashboard::enabled),
    control(Tab::Tracking, Control::Recenter, recovery_button_y - control_top, "Realign", inner_x,
            alignment_w),
    control(Tab::Tracking, Control::Acquire, recovery_button_y - control_top, "Restart tracking",
            restart_x, alignment_w),
    control(Tab::Tracking, Control::SmoothingDown, smoothing_row, "-", 942, control_height, Step),
    control(Tab::Tracking, Control::SmoothingUp, smoothing_row, "+", inner_right - control_height,
            control_height, Step),
    switch_row(Tab::Controls, Control::InputToggle, first_row, "Control Steam UI", "",
               &Dashboard::input_enabled),
    switch_row(Tab::Controls, Control::SteamShortcuts, shortcuts_row, "[Steam] shortcuts",
               "Recenter, take screenshots, and control passthrough.", &Dashboard::steam_shortcuts),
    switch_row(Tab::App, Control::Autostart, first_row, "Run at startup",
               "Start Controller Utils automatically with SteamVR.", &Dashboard::autostart),
    switch_row(Tab::App, Control::Pinned, second_row, "Pin to taskbar",
               "Keep the controller icon in Steam's bottom bar.", &Dashboard::pinned),
    switch_row(Tab::App, Control::AutomaticUpdates, automatic_updates_row, "Automatic updates",
               "Install updates while the Frame is idle."),
    control(Tab::App, Control::CheckUpdates, version_row, "Check for updates"),
    control(Tab::App, Control::ApplyUpdate, version_row, "Install update"),
    switch_row(Tab::App, Control::DebugLogging, debug_logging_row, "Debug logging",
               "Turn off after reproducing the issue to save a log.", &Dashboard::debug_recording),
    control(Tab::App, Control::SaveDebugLog, debug_log_row, "Save log"),
    navigation(Tab::Tracking),
    navigation(Tab::Controls),
    navigation(Tab::Bindings),
    navigation(Tab::App),
    {976, 740, 200, 44, Tab::Fixed, Action, Control::Quit, "Exit app"},
};

Dashboard::Dashboard(vr::IVROverlay *overlay, EventSink events, const std::filesystem::path &root)
    : api(overlay), emit(std::move(events)), panel(api), thumbnail(api),
      artwork(Canvas::artwork(root)) {
    const char *home = std::getenv("HOME");
    const std::string user = home ? home : "";
    for (const auto &directory :
         {std::string("/opt/steamvr/resources/webinterface/fonts/"),
          user + "/.local/share/Steam/steamapps/common/SteamVR/resources/webinterface/fonts/"}) {
        const auto path = directory + "motiva-sans-regular.ttf";
        if (std::filesystem::is_regular_file(path))
            FcConfigAppFontAddFile(nullptr, reinterpret_cast<const FcChar8 *>(path.c_str()));
    }
}

void Dashboard::initialize() {
    check(api->CreateDashboardOverlay("org.controllerutils.frame", "Controller Utils", panel.out(),
                                      thumbnail.out()),
          "settings panel");
    check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, true),
          "prepare taskbar icon");
    check(api->SetOverlayWidthInMeters(panel, 1.6f), "settings size");
    const vr::HmdVector2_t scale{float(width), float(height)};
    check(api->SetOverlayMouseScale(panel, &scale), "settings pointer scale");
    check(api->SetOverlayInputMethod(panel, vr::VROverlayInputMethod_Mouse), "settings pointer");
    check(api->SetOverlayFlag(panel, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true),
          "settings scroll events");
    const vr::VRTextureBounds_t bounds{0, 1, 1, 0};
    check(api->SetOverlayTextureBounds(panel, &bounds), "settings texture bounds");
    const vr::VRTextureBounds_t icon_bounds{0, 0, 1, 1};
    check(api->SetOverlayTextureBounds(thumbnail, &icon_bounds), "settings icon bounds");
    // Steam requests thumbnail metrics at app registration, including while the headset is
    // asleep.
    auto c = thumbnail_canvas.begin(128, 128);
    cairo_translate(c, 0, 128);
    cairo_scale(c, 1, -1);
    Canvas::draw_icon(c, artwork.get(), 8, 8, 112);
    thumbnail_canvas.upload(api, thumbnail);
}

bool Dashboard::accept(const ct::ui::Command &command) {
    if (const auto op = std::get_if<ct::ui::Operation>(&command);
        op && *op == ct::ui::Operation::ShowSettings) {
        show_requested = dirty = true;
        return true;
    }
    if (const auto info = std::get_if<ct::ui::AppInfo>(&command)) {
        sync(dirty, app_version, info->version);
        sync(dirty, debug_recording, info->recording);
        sync(dirty, debug_available, info->debug_available);
        sync(dirty, debug_busy, info->debug_busy);
        sync(dirty, debug_message, info->debug_message);
        return true;
    }
    const auto boxed = std::get_if<std::unique_ptr<Status>>(&command);
    if (!boxed || !*boxed)
        return false;
    const auto &next = **boxed;
    if (next.gamepad_connected)
        sync(dirty, gamepad_connected, *next.gamepad_connected);
    if (next.status_attention)
        sync(dirty, status_attention, *next.status_attention);
    if (panel && icon_ready && pinned != next.pinned)
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, !next.pinned),
              "taskbar pin");
    sync(dirty, status, next.message);
    sync(dirty, enabled, next.enabled);
    sync(dirty, smoothing, next.smoothing);
    sync_slider(pointer_angle, next.pointer_angle_deg);
    sync_slider(trackpad_sensitivity, next.trackpad_sensitivity_percent);
    sync_hold_durations(next.short_hold_ms, next.long_hold_ms);
    sync(dirty, popup, next.popup);
    sync(dirty, autostart, next.autostart);
    sync(dirty, pinned, next.pinned);
    sync(dirty, capturing, next.binding_capture);
    if (capturing || !gamepad_connected || !next.binding_message.empty() ||
        bindings != next.bindings)
        capture_pending = false;
    const auto old_recovery_height = recovery_extra_height();
    sync(dirty, bindings, next.bindings);
    if (old_recovery_height != recovery_extra_height())
        reflow(Tab::Tracking);
    sync(dirty, binding_message, next.binding_message);
    sync(dirty, steam_shortcuts, next.steam_shortcuts);
    const bool update_layout_changed = bool(update) != bool(next.update);
    sync(dirty, update, next.update);
    if (update_layout_changed)
        reflow(Tab::App);
    return true;
}

void Dashboard::set_instruction(std::string_view instruction) {
    sync(dirty, tracking_instruction, instruction);
}

void Dashboard::show_input_state(bool enabled, std::string_view state) {
    sync(dirty, input_enabled, enabled);
    sync(dirty, input_state, state);
}

Dashboard::Dropdown Dashboard::dropdown(Control action) const {
    if (const auto slot = activation_slot(action))
        return {action, binding_edit_row(*slot) + row_pitch, "Activation",
                ct::binding_mode_labels.data(), int(ct::binding_mode_labels.size())};
    auto result = tracking_dropdowns[action != Control::PopupSize];
    result.row = layout_y(Tab::Tracking, result.row);
    return result;
}

int Dashboard::dropdown_selection(Control action) const {
    if (const auto slot = activation_slot(action))
        return int(ct::displayed_mode(bindings.activation(*editing_binding, *slot))) - 1;
    return action == Control::PopupSize ? int(popup.size) : int(popup.position);
}

int Dashboard::dropdown_y(Control action) const {
    return dropdown(action).row;
}

int Dashboard::dropdown_count(Control action) const {
    return dropdown(action).count;
}

int Dashboard::dropdown_top() const {
    const int button_top = dropdown_y(open_dropdown) + control_top;
    const int menu_height = dropdown_count(open_dropdown) * popup_item_h;
    const int offset = scroll_offset();
    const int above = button_top - card_gap - menu_height;
    if (above >= view_top + offset)
        return above;
    return std::min(button_top + control_height + card_gap, view_bottom + offset - menu_height);
}

bool Dashboard::editable_activation() const {
    return editing_binding && bindings.configurable(*editing_binding);
}

int Dashboard::binding_edit_row(size_t slot) const {
    return second_row + int(slot) * row_pitch * (editable_activation() ? 2 : 1);
}

int Dashboard::bindings_last_row() const {
    return editing_binding ? binding_edit_row(ct::BindingSlots) : bindings_row(ct::BindingCount);
}

void Dashboard::cancel_binding_capture() {
    if (capturing || capture_pending) {
        emit(ct::ui::BindingEdit{"cancel", editing_binding});
        capturing = capture_pending = false;
        dirty = true;
    }
}

void Dashboard::close_binding_editor() {
    cancel_binding_capture();
    open_dropdown = Control::None;
    if (editing_binding) {
        editing_binding.reset();
        scroll[size_t(Tab::Bindings)] = bindings_scroll;
    }
    confirm_binding_reset = false;
    dirty = true;
}

bool Dashboard::binding_action(Control action) {
    if (page != Tab::Bindings)
        return false;
    const auto index = size_t(action);
    const auto capture = index - size_t(capture_slot.front());
    const auto clear = index - size_t(clear_slot.front());
    const auto edit = index - size_t(Control::EditBinding);
    switch (action) {
    case Control::BindingClose:
        close_binding_editor();
        break;
    case Control::BindingsReset:
        confirm_binding_reset = true;
        break;
    case Control::BindingsConfirmReset:
        emit(ct::ui::BindingEdit{"reset_all", {}});
        [[fallthrough]];
    case Control::BindingsCancelReset:
        confirm_binding_reset = false;
        break;
    default:
        if (!editing_binding && edit < ct::BindingCount) {
            editing_binding = ct::BindingAction(edit);
            bindings_scroll = std::exchange(scroll[size_t(Tab::Bindings)], 0);
            binding_message.clear();
        } else if (editing_binding && action == Control::BindingReset) {
            emit(ct::ui::BindingEdit{"reset", editing_binding});
        } else if (editing_binding && capture < ct::BindingSlots) {
            if (capturing || capture_pending)
                cancel_binding_capture();
            else {
                capture_pending = true;
                active_slot = capture;
                emit(ct::ui::BindingEdit{"capture", editing_binding, capture});
            }
        } else if (editing_binding && clear < ct::BindingSlots) {
            cancel_binding_capture();
            emit(ct::ui::BindingEdit{"clear", editing_binding, clear});
        } else
            return false;
    }
    hovered = Control::None;
    return dirty = true;
}

int Dashboard::recovery_extra_height() const {
    const auto lines = [&](ct::BindingAction action) {
        const auto &slots = bindings[action];
        return std::count_if(slots.begin(), slots.end(), [](auto mask) { return mask != 0; });
    };
    return recovery_hint_pitch * std::max(0, int(std::max(lines(ct::BindingAction::Realign),
                                                          lines(ct::BindingAction::Restart))) -
                                                 1);
}

int Dashboard::scroll_limit(Tab tab) const {
    const int row = tab == Tab::Bindings
                        ? bindings_last_row()
                        : pages[tab == Tab::Fixed ? size_t(Tab::App) : size_t(tab)].last_row;
    return std::max(0, layout_y(tab, row) + card_height + card_gap - view_bottom);
}

int Dashboard::scroll_offset() const {
    return int(std::lround(std::clamp(scroll[size_t(page)], 0., double(scroll_limit(page)))));
}

int Dashboard::layout_y(Tab tab, int y) const {
    if (tab == Tab::Tracking && y >= settings_heading)
        return y + recovery_extra_height();
    if (tab == Tab::App && y >= troubleshooting_heading && !update)
        return y - row_pitch;
    return y;
}

int Dashboard::button_y(const Button &button) const {
    return layout_y(button.page, button.y);
}

void Dashboard::reflow(Tab tab) {
    auto &offset = scroll[size_t(tab)];
    offset = std::min(offset, double(scroll_limit(tab)));
    if (page == tab) {
        pressed = Control::None;
        if (tab == Tab::Tracking)
            open_dropdown = Control::None;
        refresh_hover();
    }
}

void Dashboard::refresh_hover() {
    sync(dirty, hovered, hit(mouse_x, mouse_y));
}

bool Dashboard::row_visible(int y, int h) const {
    const auto offset = scroll_offset();
    return y + h > offset + view_top && y < offset + view_bottom;
}

bool Dashboard::button_visible(const Button &button) const {
    const auto action = button.action;
    if (action == Control::AutomaticUpdates)
        return bool(update);
    if (action == Control::CheckUpdates || action == Control::ApplyUpdate)
        return update && update->ready == (action == Control::ApplyUpdate);
    return true;
}

template <class Visit> void Dashboard::visit_buttons(Tab tab, Visit visit) const {
    for (const auto &button : buttons)
        if (button.page == tab)
            visit(button);
    if (page == Tab::Bindings && tab == Tab::Fixed && editing_binding)
        visit(back_button);
    if (page != Tab::Bindings || tab != Tab::Bindings)
        return;
    const auto picker = [&](int row, Control action, const char *label) {
        visit(control(Tab::Bindings, action, row, label));
    };
    const auto side = [&](int row, Control action, const char *label) {
        visit(control(Tab::Bindings, action, row, label, popup_x - card_gap - 120, 120));
    };
    const int last = bindings_last_row();
    if (editing_binding) {
        for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
            const int y = binding_edit_row(slot);
            side(y, clear_slot[slot], "Clear");
            picker(y, capture_slot[slot], "Set binding");
        }
        picker(last, Control::BindingReset, "Reset action");
    } else {
        for (size_t i = 0; i < ct::BindingCount; ++i)
            picker(bindings_row(i), Control(size_t(Control::EditBinding) + i), "Edit binding");
        if (confirm_binding_reset)
            side(last, Control::BindingsCancelReset, "Cancel");
        picker(last, confirm_binding_reset ? Control::BindingsConfirmReset : Control::BindingsReset,
               "Reset all");
    }
}

Control Dashboard::hit(float x, float y) const {
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x >= width || y < 0 || y >= height)
        return Control::None;
    const bool in_view = y >= view_top && y < view_bottom && x >= content_x;
    const int offset = scroll_offset();
    const float content_y = y + offset;
    if (page == Tab::Bindings && editing_binding && contains(back_button, back_button.y, x, y))
        return Control::BindingClose;
    const bool in_dropdown_column = in_view && x >= popup_x && x < popup_x + popup_w;
    if (in_dropdown_column) {
        if (open_dropdown != Control::None) {
            const int top = dropdown_top(),
                      end = top + dropdown_count(open_dropdown) * popup_item_h;
            if (content_y >= top && content_y < end)
                return popup_items[int(content_y - top) / popup_item_h];
        }
        const auto hits = [&](Control id) {
            const int top = dropdown_y(id) + control_top;
            return content_y >= top && content_y < top + control_height;
        };
        if (page == Tab::Tracking)
            for (const auto &item : tracking_dropdowns)
                if (hits(item.action))
                    return item.action;
        if (page == Tab::Bindings && editable_activation() && !capturing && !capture_pending)
            for (auto id : activation_dropdowns)
                if (hits(id))
                    return id;
    }
    if (open_dropdown != Control::None)
        return Control::PopupDismiss;
    if (in_view && x >= content_right) {
        if (offset > 0 && y < view_top + scroll_button_height)
            return Control::ScrollUp;
        if (offset < scroll_limit(page) && y >= view_bottom - scroll_button_height)
            return Control::ScrollDown;
    }
    if (in_view && page == Tab::Controls && x >= slider_start - 14 && x <= slider_end + 14)
        for (const auto *slider : {&pointer_angle, &trackpad_sensitivity, &short_hold, &long_hold})
            if (content_y >= slider->row && content_y < slider->row + card_height)
                return slider->action;
    Control hit = Control::None;
    visit_buttons(in_view ? page : Tab::Fixed, [&](const Button &b) {
        if (hit == Control::None &&
            contains(b, button_y(b), x, b.page == Tab::Fixed ? y : content_y) && available(b))
            hit = b.action;
    });
    return hit;
}

bool Dashboard::available(const Button &button) const {
    if (!button_visible(button))
        return false;
    const auto action = button.action;
    if (button.page == Tab::Bindings) {
        if (!editing_binding)
            return true;
        const bool busy = capturing || capture_pending;
        for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
            if (button.action == capture_slot[slot])
                return busy ? slot == active_slot : gamepad_connected;
            if (button.action == clear_slot[slot])
                return !busy && bindings[*editing_binding][slot];
        }
        return !busy;
    }
    if (action == Control::Recenter || action == Control::Acquire)
        return enabled && gamepad_connected;
    if (action == Control::SmoothingDown)
        return smoothing > 0;
    if (action == Control::SmoothingUp)
        return smoothing < 150;
    if (action == Control::DebugLogging || action == Control::SaveDebugLog)
        return !debug_busy && (action == Control::DebugLogging || debug_available);
    if (action == Control::CheckUpdates || action == Control::ApplyUpdate)
        return !update->busy;
    return true;
}

int Dashboard::slider_min(const Slider &slider) const {
    if (&slider == &long_hold)
        return std::max(slider.min, short_hold.value + slider.step);
    return slider.min;
}

int Dashboard::slider_max(const Slider &slider) const {
    if (&slider == &short_hold)
        return std::min(slider.max, long_hold.value - slider.step);
    return slider.max;
}

bool Dashboard::hold_drag_active() const {
    return slider_drag && (slider_drag->slider == &short_hold || slider_drag->slider == &long_hold);
}

void Dashboard::sync_slider(Slider &slider, int value) {
    if (slider.pending == value)
        slider.pending.reset();
    if ((!slider_drag || slider_drag->slider != &slider) && !slider.pending)
        sync(dirty, slider.value, value);
}

void Dashboard::sync_hold_durations(int short_hold_ms, int long_hold_ms) {
    if (pending_holds && pending_holds->first == short_hold_ms &&
        pending_holds->second == long_hold_ms)
        pending_holds.reset();
    if (hold_drag_active() || pending_holds)
        return;
    sync(dirty, short_hold.value, short_hold_ms);
    sync(dirty, long_hold.value, long_hold_ms);
}

void Dashboard::adjust_slider(float x) {
    if (!std::isfinite(x))
        return;
    auto &slider = *slider_drag->slider;
    const float ratio = (std::clamp(x, float(slider_start), float(slider_end)) - slider_start) /
                        (slider_end - slider_start);
    const int minimum = slider_min(slider);
    const int steps = (slider_max(slider) - minimum) / slider.step;
    const int value = minimum + std::lround(ratio * steps) * slider.step;
    sync(dirty, slider.value, value);
}

void Dashboard::finish_slider_drag() {
    if (!slider_drag)
        return;
    auto &slider = *slider_drag->slider;
    const int initial = slider_drag->initial;
    slider_drag.reset();
    // Keep the native pointer steady while it previews a slider.
    if (slider.value != initial) {
        if (&slider == &pointer_angle) {
            slider.pending = slider.value;
            emit(ct::ui::PointerAngle{slider.value});
        } else if (&slider == &trackpad_sensitivity) {
            slider.pending = slider.value;
            emit(ct::ui::TrackpadSensitivity{slider.value});
        } else {
            pending_holds = std::pair{short_hold.value, long_hold.value};
            emit(ct::ui::HoldDurations{short_hold.value, long_hold.value});
        }
    }
}

void Dashboard::cancel_pointer() {
    finish_slider_drag();
    dirty |= hovered != Control::None || pressed != Control::None || open_dropdown != Control::None;
    hovered = pressed = open_dropdown = Control::None;
    mouse_source.reset();
}

bool Dashboard::select_popup(Control action) {
    if (action == Control::BindingClose)
        return false;
    if (action == Control::PopupSize || action == Control::PopupPosition ||
        activation_slot(action)) {
        open_dropdown = open_dropdown == action ? Control::None : action;
    } else {
        const auto open = open_dropdown;
        if (open == Control::None)
            return false;
        const auto index = size_t(action) - size_t(popup_items.front());
        if (index < size_t(dropdown_count(open))) {
            if (auto slot = activation_slot(open))
                emit(ct::ui::BindingEdit{"activation", editing_binding, *slot,
                                         ct::BindingMode(index + 1)});
            else if (int(index) != dropdown_selection(open)) {
                if (open == Control::PopupSize)
                    popup.size = ct::ui::PopupSize(index);
                else
                    popup.position = ct::ui::PopupPosition(index);
                emit(ct::ui::PopupChanged{popup});
            }
        }
        open_dropdown = Control::None;
    }
    hovered = Control::None;
    dirty = true;
    return true;
}

void Dashboard::scroll_by(double distance) {
    if (!std::isfinite(distance) || slider_drag)
        return;
    const int previous = scroll_offset();
    scroll[size_t(page)] =
        std::clamp(scroll[size_t(page)] + distance, 0., double(scroll_limit(page)));
    if (scroll_offset() == previous)
        return;
    pressed = open_dropdown = Control::None;
    hovered = hit(mouse_x, mouse_y);
    dirty = true;
}

Control Dashboard::pointer(const vr::VREvent_t &event) {
    const auto type = event.eventType;
    if (type == vr::VREvent_FocusLeave || type == vr::VREvent_Modal_Cancel ||
        type == vr::VREvent_OverlayHidden || type == vr::VREvent_DashboardDeactivated) {
        cancel_binding_capture();
        if (type != vr::VREvent_FocusLeave || !slider_drag ||
            event.trackedDeviceIndex == vr::k_unTrackedDeviceIndexInvalid ||
            event.trackedDeviceIndex == slider_drag->source.first)
            cancel_pointer();
        return Control::None;
    }
    if (type == vr::VREvent_ScrollDiscrete || type == vr::VREvent_ScrollSmooth) {
        const double rate = type == vr::VREvent_ScrollSmooth ? .35 : 1.;
        scroll_by(-event.data.scroll.ydelta * row_pitch * rate);
        return Control::None;
    }
    if (type != vr::VREvent_MouseMove && type != vr::VREvent_MouseButtonDown &&
        type != vr::VREvent_MouseButtonUp)
        return Control::None;
    const MouseSource source{event.trackedDeviceIndex, event.data.mouse.cursorIndex};
    if (slider_drag && slider_drag->source != source)
        return Control::None;
    const bool move = type == vr::VREvent_MouseMove;
    const bool down = type == vr::VREvent_MouseButtonDown &&
                      event.data.mouse.button == vr::VRMouseButton_Left && !slider_drag;
    if (move || (down && mouse_source != source)) {
        const auto previous = hovered;
        // OpenVR supplies panel coordinates, independent of the texture flip.
        mouse_x = event.data.mouse.x;
        mouse_y = event.data.mouse.y;
        mouse_source = source;
        hovered = hit(mouse_x, mouse_y);
        dirty |= move && previous != hovered;
    }
    if (move) {
        if (slider_drag)
            adjust_slider(mouse_x);
    } else if (down) {
        pressed = hovered;
        dirty |= pressed != Control::None;
        for (auto *slider : {&pointer_angle, &trackpad_sensitivity, &short_hold, &long_hold})
            if (pressed == slider->action) {
                slider_drag = SliderDrag{source, slider, slider->value};
                adjust_slider(mouse_x);
                break;
            }
    } else if (type == vr::VREvent_MouseButtonUp &&
               event.data.mouse.button == vr::VRMouseButton_Left) {
        const auto action = pressed == hovered && !slider_drag ? hovered : Control::None;
        finish_slider_drag();
        dirty |= pressed != Control::None;
        pressed = Control::None;
        if (action == Control::ScrollUp || action == Control::ScrollDown) {
            scroll_by(action == Control::ScrollUp ? -row_pitch : row_pitch);
            return Control::None;
        }
        return action != Control::None && !select_popup(action) ? action : Control::None;
    }
    return Control::None;
}

void Dashboard::events() {
    vr::VREvent_t event{};
    for (int count = 0; count < 64 && api->PollNextOverlayEvent(panel, &event, sizeof(event));
         ++count) {
        const auto action = pointer(event);
        if (action >= Control::TrackingTab && action <= Control::AppTab) {
            if (page == Tab::Bindings)
                close_binding_editor();
            page = Tab(size_t(action) - size_t(Control::TrackingTab));
            cancel_pointer();
            dirty = true;
        } else if (action != Control::None && !binding_action(action)) {
            emit(ct::ui::Action{action_names.at(size_t(action) - size_t(Control::Toggle))});
        }
    }
}

void Dashboard::card(cairo_t *c, int y, uint32_t ink) const {
    Canvas::rectangle(c, content_x, y, content_width, card_height, ink);
}

void Dashboard::row(cairo_t *c, int y, std::string_view title, std::string_view description,
                    int text_width, bool focus) const {
    if (!row_visible(y))
        return;
    card(c, y, focus ? Palette::white : Palette::card);
    if (description.empty())
        canvas.centered(c, inner_x, y, text_width, card_height, title, 27,
                        focus ? Palette::background : Palette::text, true);
    else
        canvas.pair(c, inner_x, y, text_width, card_height, title, description, 27, 20,
                    focus ? Palette::background : Palette::text,
                    focus ? Palette::control : Palette::muted);
}

void Dashboard::paint_dropdown(cairo_t *c, Control action, const std::string &description) const {
    const auto item = dropdown(action);
    const int y = item.row;
    if (!row_visible(y))
        return;
    row(c, y, item.title, description, popup_x - inner_x - padding);
    const bool focus = hovered == action, open = open_dropdown == action;
    Canvas::rectangle(c, popup_x, y + control_top, popup_w, control_height,
                      focus  ? Palette::white
                      : open ? Palette::open
                             : Palette::control);
    const uint32_t ink = focus ? Palette::background : Palette::text;
    canvas.centered(c, popup_x + padding, y, popup_w - 2 * padding - 20, card_height,
                    item.labels[dropdown_selection(action)], 24, ink, true);
    Canvas::chevron(c, popup_x + popup_w - padding, y + card_height / 2., 7, 3, 4,
                    open && dropdown_top() < y ? -1 : 1, ink);
}

void Dashboard::paint_popup_menu(cairo_t *c) const {
    const auto item = dropdown(open_dropdown);
    const int top = dropdown_top(), current = dropdown_selection(open_dropdown);
    cairo_save(c);
    Canvas::rounded_path(c, popup_x, top, popup_w, item.count * popup_item_h, 8);
    cairo_clip(c);
    for (int i = 0; i < item.count; ++i) {
        const bool selected = i == current, focus = hovered == popup_items[i];
        const int y = top + i * popup_item_h;
        Canvas::rectangle(c, popup_x, y, popup_w, popup_item_h,
                          focus ? Palette::white : (selected ? Palette::control : Palette::card));
        if (selected && !focus)
            Canvas::rectangle(c, popup_x, y, 4, popup_item_h, Palette::accent);
        canvas.centered(c, popup_x + padding, y, popup_w - 2 * padding, popup_item_h,
                        item.labels[i], 23, focus ? Palette::background : Palette::text, true);
    }
    cairo_restore(c);
}

void Dashboard::paint_tracking(cairo_t *c) const {
    card(c, first_row);
    if (status_attention)
        Canvas::rectangle(c, content_x, first_row, 4, card_height, Palette::warning);
    canvas.pair(c, inner_x, first_row, content_width - 2 * padding, card_height,
                status_attention ? "Needs attention" : "Tracking status", tracking_status(), 25, 18,
                status_attention ? Palette::warning : Palette::text, Palette::secondary, 8, 3, 3);
    const int extra = recovery_extra_height();
    Canvas::rectangle(c, content_x, recovery_row, content_width,
                      recovery_bottom - recovery_row + extra, Palette::card);
    const auto hint = [&](int x, ct::BindingAction action) {
        int line = 0;
        const int size = extra ? 17 : 19;
        for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
            const auto mask = bindings[action][slot];
            if (!mask)
                continue;
            auto keys = ButtonGlyphs::binding(ct::binding_label(mask));
            const auto method =
                " (" + ct::activation_hint(bindings.activation(action, slot), hold_timings()) + ")";
            std::string ellipsis;
            while (canvas.glyphs.layout(c, keys + ellipsis + method, size).x_advance >
                   alignment_w) {
                const auto separator = keys.rfind(" + ");
                if (separator == std::string::npos)
                    break;
                keys.resize(separator);
                ellipsis = " + ...";
            }
            canvas.centered(c, x, recovery_hint_y + recovery_hint_pitch * line++, alignment_w,
                            recovery_hint_height, keys + ellipsis + method, size, Palette::muted);
        }
        if (!line)
            canvas.centered(c, x, recovery_hint_y, alignment_w, recovery_hint_height, "Unbound",
                            size, Palette::muted);
    };
    hint(inner_x, ct::BindingAction::Realign);
    hint(restart_x, ct::BindingAction::Restart);

    section_title(c, layout_y(page, settings_heading), "Settings");
    row(c, layout_y(page, smoothing_row), "Motion smoothing",
        "Softens position corrections when the LED returns.", 614);
    canvas.centered(c, 1000, layout_y(page, smoothing_row), 94, card_height,
                    std::to_string(smoothing) + " ms", 22);
    for (const auto &item : tracking_dropdowns)
        paint_dropdown(c, item.action);
}

void Dashboard::section_title(cairo_t *c, int y, const char *label) const {
    if (!row_visible(y, section_heading_height))
        return;
    canvas.text(c, content_x, y + 22, label, 25, Palette::secondary);
}

void Dashboard::paint_slider(cairo_t *c, const Slider &slider, const std::string &label) const {
    if (!row_visible(slider.row))
        return;
    row(c, slider.row, slider.title, slider.description, 528);
    constexpr int span = slider_end - slider_start;
    const int minimum = slider_min(slider), maximum = slider_max(slider);
    const double knob = slider_start + span * double(slider.value - minimum) / (maximum - minimum);
    canvas.centered(c, slider_start, slider.row + 8, span, 38, label, 22);
    const int track_y = slider.row + 62;
    Canvas::rectangle(c, slider_start, track_y - 3, span, 6, Palette::disabled);
    Canvas::rectangle(c, slider_start, track_y - 3, knob - slider_start, 6, Palette::accent);
    Canvas::color(c, hovered == slider.action || pressed == slider.action ? Palette::white
                                                                          : Palette::text);
    cairo_arc(c, knob, track_y, 11, 0, 6.283185307);
    cairo_fill(c);
}

void Dashboard::paint_controls(cairo_t *c) const {
    const int degrees = pointer_angle.value;
    const auto angle_label = std::to_string(std::abs(degrees)) + "°" +
                             (degrees < 0   ? " down"
                              : degrees > 0 ? " up"
                                            : "");
    paint_slider(c, pointer_angle, angle_label);
    const int percent = trackpad_sensitivity.value;
    std::string sensitivity_label = std::to_string(percent / 100);
    if (percent % 100)
        sensitivity_label += "." + std::to_string(percent % 100 / 10);
    paint_slider(c, trackpad_sensitivity, sensitivity_label + "×");
    section_title(c, hold_heading, "Hold durations");
    paint_slider(c, short_hold, ct::hold_duration_seconds(short_hold.value) + " s");
    paint_slider(c, long_hold, ct::hold_duration_seconds(long_hold.value) + " s");
    section_title(c, navigation_heading, "Navigation and typing");
    card(c, navigation_row);
    const auto tip = [&](int line, const char *label, const char *description) {
        const int y = navigation_row + 9 + 26 * line;
        canvas.centered(c, inner_x, y, 170, 26, label, 22, Palette::text, true);
        canvas.centered(c, inner_x + 176, y, inner_right - inner_x - 176, 26, description, 20,
                        Palette::secondary, true);
    };
    tip(0, "Point or swipe",
        "Aim the controller. Swipe [RightPad] for a cursor. Lift to aim again.");
    tip(1, "Click", "Click, right-click, and Back can be changed in Bindings.");
    tip(2, "Scroll", "[RightStick] or [LeftPad] to scroll.");
    row(c, keyboard_row, "Keyboard",
        "Look at the keys and touch the pads to type. Lift both pads to aim.");
}

std::string Dashboard::binding_text(ct::BindingAction action, bool include_activation) const {
    std::string text;
    for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
        const auto mask = bindings[action][slot];
        if (!mask)
            continue;
        if (!text.empty())
            text += " / ";
        text += ButtonGlyphs::binding(ct::binding_label(mask));
        if (include_activation && bindings.configurable(action))
            text +=
                " (" + ct::activation_hint(bindings.activation(action, slot), hold_timings()) + ")";
    }
    return text.empty() ? "Unbound" : text;
}

void Dashboard::paint_bindings(cairo_t *c) const {
    if (editing_binding) {
        const auto &definition = ct::BindingDefinitions[ct::binding_index(*editing_binding)];
        const auto hint = !binding_message.empty() ? binding_message
                          : capturing || capture_pending
                              ? "Release buttons, then press one or hold a chord."
                          : !gamepad_connected ? "Connect a Steam Controller to capture a binding."
                          : editable_activation() ? "Choose buttons and activation for each slot."
                                                  : definition.hint;
        row(c, first_row, definition.label, hint);
        for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
            const auto mask = bindings[*editing_binding][slot];
            row(c, binding_edit_row(slot), slot_labels[slot],
                mask ? ButtonGlyphs::binding(ct::binding_label(mask)) : "Unbound",
                popup_x - card_gap - 120 - inner_x - padding);
            if (editable_activation()) {
                const auto mode = bindings.activation(*editing_binding, slot);
                std::string help = ct::activation_hint(mode, hold_timings());
                if (mode == ct::Activation::Hold ||
                    (mode == ct::Activation::CustomHold && (mask & ct::SteamButton)))
                    help = "release after " + ct::hold_duration_hint(short_hold.value) +
                           " and before 4";
                help[0] = char(std::toupper(static_cast<unsigned char>(help[0])));
                paint_dropdown(c, activation_dropdowns[slot], help + ".");
            }
        }
        row(c, bindings_last_row(), "Restore default",
            "Restore just this action's original bindings.", popup_x - inner_x - padding);
        return;
    }
    for (size_t group = 0; group < binding_group_start.size(); ++group)
        section_title(c, bindings_row(binding_group_start[group]) - section_heading_height,
                      binding_group_label[group]);
    for (size_t i = 0; i < ct::BindingCount; ++i) {
        const auto y = bindings_row(i);
        if (row_visible(y))
            row(c, y, ct::BindingDefinitions[i].label, binding_text(ct::BindingAction(i), true),
                popup_x - inner_x - padding);
    }
    row(c, bindings_last_row(), "Restore all defaults",
        confirm_binding_reset ? "Replace all custom bindings?"
                              : "Reset every action to its original bindings.",
        popup_x - card_gap - 120 - inner_x - padding);
}

void Dashboard::paint_app(cairo_t *c) const {
    section_title(c, updates_heading, "Updates");
    row(c, version_row, "Version " + app_version,
        update ? update->message : "Install a package for your SteamOS channel to update.",
        update ? popup_x - inner_x - padding : 752);
    section_title(c, layout_y(page, troubleshooting_heading), "Troubleshooting");
    row(c, layout_y(page, debug_log_row), "Debug log",
        debug_message.empty() ? "Debug logs are saved in Downloads." : debug_message,
        popup_x - inner_x - padding);
}

void Dashboard::paint_button(cairo_t *c, const Button &b) const {
    if (!button_visible(b))
        return;
    const auto action = b.action;
    const int y = button_y(b);
    if (b.page != Tab::Fixed && !row_visible(y, b.h))
        return;
    const bool active = available(b), focus = hovered == action && active;
    if (b.kind == Switch) {
        if (action == Control::InputToggle && !input_enabled) {
            const auto toggle = binding_text(ct::BindingAction::Toggle, true);
            row(c, y, b.label,
                toggle == "Unbound" ? "Use this switch to turn on."
                                    : "Use " + toggle + " or this switch to turn on.",
                752, focus);
        } else
            row(c, y, b.label, action == Control::InputToggle ? input_state : b.description, 752,
                focus);
        const bool on = b.value ? this->*b.value : update->automatic;
        const double cy = y + b.h / 2.;
        Canvas::color(c, on ? Palette::accent : Palette::disabled);
        Canvas::rounded_path(c, inner_right - 72, cy - 18, 72, 36, 18);
        cairo_fill(c);
        Canvas::color(c, Palette::white);
        cairo_arc(c, on ? inner_right - 18 : inner_right - 54, cy, 13, 0, 6.283185307);
        cairo_fill(c);
        return;
    }
    const bool selected =
        b.kind == Navigation && size_t(page) == size_t(action) - size_t(Control::TrackingTab);
    Canvas::rectangle(
        c, b.x, y, b.w, b.h,
        focus ? (pressed == b.action ? Palette::secondary : Palette::white)
              : (selected || b.kind != Navigation ? Palette::control : Palette::sidebar));
    if (selected && !focus)
        Canvas::rectangle(c, b.x, y, 4, b.h, Palette::accent);
    std::string_view label = b.label;
    if (page == Tab::Bindings && (capturing || capture_pending) &&
        b.action == capture_slot[active_slot])
        label = "Cancel capture";
    const double size = b.kind == Step ? 30 : action == Control::Quit ? 21 : 24;
    const int inset = b.kind == Navigation ? padding : card_gap;
    canvas.centered(c, b.x + inset, y, b.w - 2 * inset, b.h, label, size,
                    !active ? Palette::disabled
                    : focus ? Palette::background
                            : Palette::white,
                    b.kind == Navigation);
}

void Dashboard::paint_scrollbar(cairo_t *c) const {
    const int limit = scroll_limit(page), offset = scroll_offset();
    if (!limit)
        return;
    const int rail_top = view_top + scroll_button_height,
              span = view_height - 2 * scroll_button_height;
    const double thumb = span * double(view_height) / (view_height + limit);
    const double x = content_right + padding / 2.;
    Canvas::rectangle(c, x - 2, rail_top, 4, span, Palette::card);
    Canvas::rectangle(c, x - 3, rail_top + (span - thumb) * offset / limit, 6, thumb,
                      Palette::disabled);
    const auto arrow = [&](int y, int direction, bool enabled, Control action) {
        Canvas::chevron(c, x, y, 5, 2, 3, direction,
                        !enabled            ? Palette::control
                        : hovered == action ? Palette::white
                                            : Palette::secondary);
    };
    arrow(view_top + scroll_button_height / 2, -1, offset > 0, Control::ScrollUp);
    arrow(view_bottom - scroll_button_height / 2, 1, offset < limit, Control::ScrollDown);
}

void Dashboard::paint(cairo_t *c) const {
    cairo_save(c);
    Canvas::color(c, Palette::background);
    cairo_paint(c);
    Canvas::rectangle(c, 0, 0, 256, height, Palette::sidebar);
    cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    Canvas::draw_icon(c, artwork.get(), padding, 38, 48);
    canvas.pair(c, 88, 26, 144, 72, "Controller", "Utils", 25, 25, Palette::text, Palette::text, 6);
    if (page == Tab::Bindings && editing_binding) {
        const int title_x = back_binding_x + back_binding_w + padding;
        canvas.text(c, title_x, 66, "Edit binding", 40);
        canvas.text(c, title_x, 101, "Steam Controller shortcuts", 21, Palette::muted);
    } else {
        const auto &tab = pages[size_t(page)];
        canvas.text(c, content_x, 66, tab.title, 40);
        canvas.text(c, content_x, 101, tab.subtitle, 21, Palette::muted);
    }

    cairo_save(c);
    cairo_rectangle(c, content_x, view_top, content_width, view_height);
    cairo_clip(c);
    cairo_translate(c, 0, -scroll_offset());
    (this->*pages[size_t(page)].paint)(c);
    visit_buttons(page, [&](const Button &b) { paint_button(c, b); });
    if (open_dropdown != Control::None)
        paint_popup_menu(c);
    cairo_restore(c);
    paint_scrollbar(c);

    Canvas::rectangle(c, 256, footer_y, width - 256, 1, Palette::control);
    canvas.centered(c, content_x, footer_y, 640, height - footer_y,
                    "Steam Controller for Steam Frame", 20, Palette::muted, true);
    canvas.centered(c, padding, footer_y, 208, height - footer_y, app_version, 18, Palette::muted,
                    true);
    visit_buttons(Tab::Fixed, [&](const Button &b) { paint_button(c, b); });
    cairo_restore(c);
}

void Dashboard::render(bool head_valid, bool dashboard_visible) {
    if ((capturing || capture_pending || slider_drag) &&
        (!head_valid || !dashboard_visible || !api->IsActiveDashboardOverlay(panel))) {
        cancel_binding_capture();
        cancel_pointer();
    }
    if (!icon_ready) {
        uint32_t w = 0, h = 0;
        if (!api->GetOverlayTextureSize(thumbnail, &w, &h) && w == 128 && h == 128) {
            check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, !pinned),
                  "show taskbar icon");
            icon_ready = true;
        }
    }
    if (!head_valid || (submitted && !show_requested && (!dirty || !dashboard_visible)))
        return;
    paint(canvas.begin(width, height));
    canvas.upload(api, panel);
    if (show_requested) {
        api->ShowDashboard("org.controllerutils.frame");
        show_requested = false;
    }
    submitted = true;
    dirty = false;
}

} // namespace ct::ui
