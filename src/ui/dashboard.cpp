#include "dashboard.h"
#include "vr.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fontconfig/fontconfig.h>

namespace ct::ui {
namespace {
std::string_view action_name(Control control) {
    constexpr std::array names{
        "toggle",        "recenter",        "acquire",       "smoothing_down", "smoothing_up",
        "input_toggle",  "steam_shortcuts", "autostart",     "pinned",         "automatic_updates",
        "check_updates", "apply_update",    "debug_logging", "save_debug_log", "quit"};
    static_assert(names.size() == size_t(Control::Quit) - size_t(Control::Toggle) + 1);
    return names.at(size_t(control) - size_t(Control::Toggle));
}

bool contains(const Dashboard::Button &button, int top, float x, float y) {
    return x >= button.x && x < button.x + button.w && y >= top && y < top + button.h;
}
} // namespace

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
        dirty |= app_version != info->version || debug_recording != info->recording ||
                 debug_available != info->debug_available || debug_busy != info->debug_busy ||
                 debug_message != info->debug_message;
        app_version = info->version;
        debug_recording = info->recording;
        debug_available = info->debug_available;
        debug_busy = info->debug_busy;
        debug_message = info->debug_message;
        return true;
    }
    const auto boxed = std::get_if<std::unique_ptr<Status>>(&command);
    if (!boxed || !*boxed)
        return false;
    const auto &next = *boxed;
    if (next->gamepad_connected) {
        dirty |= gamepad_connected != *next->gamepad_connected;
        gamepad_connected = *next->gamepad_connected;
    }
    if (next->status_attention) {
        dirty |= status_attention != *next->status_attention;
        status_attention = *next->status_attention;
    }
    dirty |= next->message != status || next->enabled != enabled || smoothing != next->smoothing;
    dirty |= autostart != next->autostart || pinned != next->pinned;
    if (panel && icon_ready && pinned != next->pinned)
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, !next->pinned),
              "taskbar pin");
    status = next->message;
    enabled = next->enabled;
    smoothing = next->smoothing;
    sync_slider(pointer_angle, next->pointer_angle_deg);
    sync_slider(trackpad_sensitivity, next->trackpad_sensitivity_percent);
    dirty |= popup != next->popup;
    popup = next->popup;
    autostart = next->autostart;
    pinned = next->pinned;
    dirty |= capturing != next->binding_capture;
    capturing = next->binding_capture;
    if (capturing || !gamepad_connected || !next->binding_message.empty() ||
        bindings != next->bindings)
        capture_pending = false;
    dirty |= bindings != next->bindings || binding_message != next->binding_message;
    const auto old_recovery_height = recovery_extra_height();
    bindings = next->bindings;
    if (old_recovery_height != recovery_extra_height()) {
        scroll[size_t(Tab::Tracking)] =
            std::min(scroll[size_t(Tab::Tracking)], double(scroll_limit(Tab::Tracking)));
        if (page == Tab::Tracking) {
            pressed = Control::None;
            open_dropdown = Control::None;
            hovered = hit(mouse_x, mouse_y);
        }
    }
    binding_message = next->binding_message;
    dirty |= steam_shortcuts != next->steam_shortcuts;
    steam_shortcuts = next->steam_shortcuts;
    dirty |= !(update == next->update);
    const bool reflow = bool(update) != bool(next->update);
    update = next->update;
    if (reflow) {
        scroll[size_t(Tab::App)] =
            std::min(scroll[size_t(Tab::App)], double(scroll_limit(Tab::App)));
        if (page == Tab::App) {
            pressed = Control::None;
            hovered = hit(mouse_x, mouse_y);
        }
    }
    return true;
}

void Dashboard::set_instruction(std::string_view instruction) {
    dirty |= tracking_instruction != instruction;
    tracking_instruction = instruction;
}

void Dashboard::show_input_state(bool enabled, std::string_view state) {
    dirty |= input_enabled != enabled || input_state != state;
    input_enabled = enabled;
    input_state = state;
}

int Dashboard::dropdown_y(Control dropdown) const {
    if (const auto slot = activation_slot(dropdown))
        return binding_edit_row(*slot) + row_pitch;
    return layout_y(Tab::Tracking,
                    dropdown == Control::PopupSize ? popup_size_y : popup_position_y);
}

int Dashboard::dropdown_count(Control dropdown) const {
    if (activation_slot(dropdown))
        return ct::binding_mode_labels.size();
    return dropdown == Control::PopupSize ? ct::ui::popup_size_labels.size()
                                          : ct::ui::popup_position_labels.size();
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
    if (action == Control::BindingClose) {
        close_binding_editor();
    } else if (action == Control::BindingsReset) {
        confirm_binding_reset = true;
    } else if (action == Control::BindingsCancelReset || action == Control::BindingsConfirmReset) {
        if (action == Control::BindingsConfirmReset)
            emit(ct::ui::BindingEdit{"reset_all", {}});
        confirm_binding_reset = false;
    } else if (editing_binding) {
        if (action == Control::BindingReset) {
            emit(ct::ui::BindingEdit{"reset", editing_binding});
        } else {
            const auto set = std::find(capture_slot.begin(), capture_slot.end(), action);
            const auto clear = std::find(clear_slot.begin(), clear_slot.end(), action);
            if (set != capture_slot.end()) {
                if (capturing || capture_pending)
                    cancel_binding_capture();
                else {
                    capture_pending = true;
                    active_slot = size_t(set - capture_slot.begin());
                    emit(ct::ui::BindingEdit{"capture", editing_binding, active_slot});
                }
            } else if (clear != clear_slot.end()) {
                cancel_binding_capture();
                emit(ct::ui::BindingEdit{"clear", editing_binding,
                                         size_t(clear - clear_slot.begin())});
            } else
                return false;
        }
    } else if (action >= Control::EditBinding &&
               size_t(action) - size_t(Control::EditBinding) < ct::BindingCount) {
        editing_binding = ct::BindingAction(size_t(action) - size_t(Control::EditBinding));
        bindings_scroll = scroll[size_t(Tab::Bindings)];
        scroll[size_t(Tab::Bindings)] = 0;
        binding_message.clear();
    } else
        return false;
    hovered = Control::None;
    dirty = true;
    return true;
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
    const int row = tab == Tab::Tracking   ? popup_position_y
                    : tab == Tab::Controls ? keyboard_row
                    : tab == Tab::Bindings ? bindings_last_row()
                                           : debug_log_row;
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
    if (page != Tab::Bindings)
        return;
    if (tab == Tab::Fixed) {
        if (editing_binding)
            visit(back_button);
        return;
    }
    if (tab != Tab::Bindings)
        return;
    const auto control = [&](int x, int w, int row, Control action, const char *label) {
        visit(
            Button{x, row + control_top, w, control_height, Tab::Bindings, Action, action, label});
    };
    if (editing_binding) {
        for (size_t slot = 0; slot < ct::BindingSlots; ++slot) {
            const int y = binding_edit_row(slot);
            control(popup_x - card_gap - 120, 120, y, clear_slot[slot], "Clear");
            control(popup_x, picker_width, y, capture_slot[slot], "Set binding");
        }
        control(popup_x, picker_width, bindings_last_row(), Control::BindingReset, "Reset action");
    } else {
        for (size_t i = 0; i < ct::BindingCount; ++i)
            control(popup_x, picker_width, bindings_row(i),
                    Control(size_t(Control::EditBinding) + i), "Edit binding");
        if (confirm_binding_reset) {
            control(popup_x - card_gap - 120, 120, bindings_last_row(),
                    Control::BindingsCancelReset, "Cancel");
            control(popup_x, picker_width, bindings_last_row(), Control::BindingsConfirmReset,
                    "Reset all");
        } else
            control(popup_x, picker_width, bindings_last_row(), Control::BindingsReset,
                    "Reset all");
    }
}

Control Dashboard::hit(float x, float y) const {
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x >= width || y < 0 || y >= height)
        return Control::None;
    const bool in_view = y >= view_top && y < view_bottom && x >= content_x;
    const float content_y = y + scroll_offset();
    if (page == Tab::Bindings && editing_binding && contains(back_button, back_button.y, x, y))
        return Control::BindingClose;
    const bool in_dropdown_column = in_view && x >= popup_x && x < popup_x + popup_w;
    if (open_dropdown != Control::None && in_dropdown_column && content_y >= dropdown_top() &&
        content_y < dropdown_top() + dropdown_count(open_dropdown) * popup_item_h)
        return popup_items[int(content_y - dropdown_top()) / popup_item_h];
    if (in_dropdown_column) {
        const auto hits = [&](Control id) {
            const int top = dropdown_y(id) + control_top;
            return content_y >= top && content_y < top + control_height;
        };
        if (page == Tab::Tracking) {
            for (auto id : {Control::PopupSize, Control::PopupPosition})
                if (hits(id))
                    return id;
        }
        if (page == Tab::Bindings && editable_activation() && !capturing && !capture_pending)
            for (auto id : activation_dropdowns)
                if (hits(id))
                    return id;
    }
    if (open_dropdown != Control::None)
        return Control::PopupDismiss;
    if (in_view && x >= content_right && scroll_limit(page)) {
        if (scroll_offset() > 0 && y < view_top + scroll_button_height)
            return Control::ScrollUp;
        if (scroll_offset() < scroll_limit(page) && y >= view_bottom - scroll_button_height)
            return Control::ScrollDown;
    }
    if (in_view && page == Tab::Controls && x >= slider_start - 14 && x <= slider_end + 14)
        for (const auto *slider : {&pointer_angle, &trackpad_sensitivity})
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

void Dashboard::sync_slider(Slider &slider, int value) {
    if (slider.pending == value)
        slider.pending.reset();
    if ((!slider_drag || slider_drag->slider != &slider) && !slider.pending) {
        dirty |= slider.value != value;
        slider.value = value;
    }
}

void Dashboard::adjust_slider(float x) {
    if (!std::isfinite(x))
        return;
    auto &slider = *slider_drag->slider;
    const float ratio = (std::clamp(x, float(slider_start), float(slider_end)) - slider_start) /
                        (slider_end - slider_start);
    const int steps = (slider.max - slider.min) / slider.step;
    const int value = slider.min + std::lround(ratio * steps) * slider.step;
    dirty |= slider.value != value;
    slider.value = value;
}

void Dashboard::finish_slider_drag() {
    if (!slider_drag)
        return;
    auto &slider = *slider_drag->slider;
    const int initial = slider_drag->initial;
    slider_drag.reset();
    // Keep the native pointer steady while it previews either slider.
    if (slider.value != initial) {
        slider.pending = slider.value;
        if (&slider == &pointer_angle)
            emit(ct::ui::PointerAngle{slider.value});
        else
            emit(ct::ui::TrackpadSensitivity{slider.value});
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
    } else if (open_dropdown != Control::None) {
        const auto item = std::find(popup_items.begin(), popup_items.end(), action);
        const auto index = item - popup_items.begin();
        if (item != popup_items.end() && index < dropdown_count(open_dropdown)) {
            if (auto slot = activation_slot(open_dropdown)) {
                const auto mode = ct::BindingMode(index + 1);
                emit(ct::ui::BindingEdit{"activation", editing_binding, *slot, mode});
            } else {
                auto next = popup;
                if (open_dropdown == Control::PopupSize)
                    next.size = ct::ui::PopupSize(index);
                else
                    next.position = ct::ui::PopupPosition(index);
                if (next != popup) {
                    popup = next;
                    emit(ct::ui::PopupChanged{popup});
                }
            }
        }
        open_dropdown = Control::None;
    } else
        return false;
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
    if (event.eventType == vr::VREvent_MouseMove) {
        // OpenVR supplies panel coordinates, the texture flip is not an input transform.
        mouse_x = event.data.mouse.x;
        mouse_y = event.data.mouse.y;
        mouse_source = source;
        const auto next = hit(mouse_x, mouse_y);
        dirty |= next != hovered;
        hovered = next;
        if (slider_drag)
            adjust_slider(mouse_x);
    } else if (type == vr::VREvent_MouseButtonDown &&
               event.data.mouse.button == vr::VRMouseButton_Left && !slider_drag) {
        if (mouse_source != source) {
            mouse_x = event.data.mouse.x;
            mouse_y = event.data.mouse.y;
            hovered = hit(mouse_x, mouse_y);
            mouse_source = source;
        }
        pressed = hovered;
        dirty |= pressed != Control::None;
        for (auto *slider : {&pointer_angle, &trackpad_sensitivity})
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
            emit(ct::ui::Action{std::string(action_name(action))});
        }
    }
}

void Dashboard::card(cairo_t *c, int y, uint32_t ink) const {
    Canvas::rectangle(c, content_x, y, content_width, card_height, ink);
}

void Dashboard::row(cairo_t *c, int y, const std::string &title, const std::string &description,
                    int text_width) const {
    if (!row_visible(y))
        return;
    bool focus = false;
    for (const auto &b : buttons)
        if (b.page == page && button_y(b) == y && b.kind == Switch && available(b))
            focus = hovered == b.action;
    card(c, y, focus ? Palette::white : Palette::card);
    if (description.empty())
        canvas.centered(c, inner_x, y, text_width, card_height, title, 27,
                        focus ? Palette::background : Palette::text, true);
    else
        canvas.pair(c, inner_x, y, text_width, card_height, title, description, 27, 20,
                    focus ? Palette::background : Palette::text,
                    focus ? Palette::control : Palette::muted);
}

void Dashboard::paint_dropdown(cairo_t *c, Control dropdown, const char *title, const char *value,
                               const std::string &description) const {
    const int y = dropdown_y(dropdown);
    if (!row_visible(y))
        return;
    row(c, y, title, description, popup_x - inner_x - padding);
    const bool focus = hovered == dropdown;
    Canvas::rectangle(c, popup_x, y + control_top, popup_w, control_height,
                      focus ? Palette::white
                            : (open_dropdown == dropdown ? Palette::open : Palette::control));
    const uint32_t ink = focus ? Palette::background : Palette::text;
    canvas.centered(c, popup_x + padding, y, popup_w - 2 * padding - 20, card_height, value, 24,
                    ink, true);
    const double cx = popup_x + popup_w - padding, cy = y + card_height / 2.;
    const int direction = open_dropdown == dropdown && dropdown_top() < y ? -1 : 1;
    Canvas::color(c, ink);
    cairo_set_line_width(c, 2.5);
    cairo_move_to(c, cx - 7, cy - 3 * direction);
    cairo_line_to(c, cx, cy + 4 * direction);
    cairo_line_to(c, cx + 7, cy - 3 * direction);
    cairo_stroke(c);
}

void Dashboard::paint_popup_menu(cairo_t *c) const {
    const bool size = open_dropdown == Control::PopupSize;
    const auto activation = activation_slot(open_dropdown);
    const auto top = dropdown_top();
    const auto count = dropdown_count(open_dropdown);
    cairo_save(c);
    Canvas::rounded_path(c, popup_x, top, popup_w, count * popup_item_h, 8);
    cairo_clip(c);
    for (int i = 0; i < count; ++i) {
        const int current =
            activation
                ? int(ct::displayed_mode(bindings.activation(*editing_binding, *activation))) - 1
                : (size ? int(popup.size) : int(popup.position));
        const bool selected = i == current;
        const bool focus = hovered == popup_items[i];
        const int y = top + i * popup_item_h;
        Canvas::rectangle(c, popup_x, y, popup_w, popup_item_h,
                          focus ? Palette::white : (selected ? Palette::control : Palette::card));
        if (selected && !focus)
            Canvas::rectangle(c, popup_x, y, 4, popup_item_h, Palette::accent);
        canvas.centered(
            c, popup_x + padding, y, popup_w - 2 * padding, popup_item_h,
            activation ? ct::binding_mode_labels[i]
                       : (size ? ct::ui::popup_size_labels[i] : ct::ui::popup_position_labels[i]),
            23, focus ? Palette::background : Palette::text, true);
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
    row(c, second_row, "Enable tracking", "");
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
                " (" + std::string(ct::activation_hint(bindings.activation(action, slot))) + ")";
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
    paint_dropdown(c, Control::PopupSize, "Popup size", ct::ui::popup_size_labels[int(popup.size)]);
    paint_dropdown(c, Control::PopupPosition, "Popup position",
                   ct::ui::popup_position_labels[int(popup.position)]);
}

void Dashboard::section_title(cairo_t *c, int y, const char *label) const {
    if (!row_visible(y, section_heading_height))
        return;
    canvas.text(c, content_x, y + 22, label, 25, Palette::secondary);
}

void Dashboard::paint_slider(cairo_t *c, const Slider &slider, const std::string &label) const {
    if (!row_visible(slider.row))
        return;
    const int span = slider_end - slider_start;
    const double knob =
        slider_start + span * double(slider.value - slider.min) / (slider.max - slider.min);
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
    const auto toggle = binding_text(ct::BindingAction::Toggle, true);
    row(c, first_row, "Control Steam UI",
        input_enabled         ? input_state
        : toggle == "Unbound" ? "Use this switch to turn on."
                              : "Use " + toggle + " or this switch to turn on.");
    row(c, angle_row, "Pointer angle", "Adjusts the aim for the laser and pad cursor.", 528);
    const int degrees = pointer_angle.value;
    const auto angle_label = std::to_string(std::abs(degrees)) + "°" +
                             (degrees < 0   ? " down"
                              : degrees > 0 ? " up"
                                            : "");
    paint_slider(c, pointer_angle, angle_label);
    row(c, sensitivity_row, "Trackpad sensitivity",
        "Adjusts cursor speed when swiping the right pad.", 528);
    const int percent = trackpad_sensitivity.value;
    std::string sensitivity_label = std::to_string(percent / 100);
    if (percent % 100)
        sensitivity_label += "." + std::to_string(percent % 100 / 10);
    paint_slider(c, trackpad_sensitivity, sensitivity_label + "×");
    section_title(c, navigation_heading, "Navigation and typing");
    row(c, shortcuts_row, "[Steam] shortcuts",
        "Recenter, take screenshots, and control passthrough.");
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
                " (" + std::string(ct::activation_hint(bindings.activation(action, slot))) + ")";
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
                std::string help = ct::activation_hint(mode);
                if (mode == ct::Activation::Hold ||
                    (mode == ct::Activation::CustomHold && (mask & ct::SteamButton)))
                    help = "release after 1 second and before 4";
                help[0] = char(std::toupper(static_cast<unsigned char>(help[0])));
                paint_dropdown(c, activation_dropdowns[slot], "Activation",
                               ct::binding_mode_labels[size_t(ct::displayed_mode(mode)) - 1],
                               help + ".");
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
    row(c, first_row, "Run at startup", "Start Controller Utils automatically with SteamVR.");
    row(c, second_row, "Pin to taskbar", "Keep the controller icon in Steam's bottom bar.");
    section_title(c, updates_heading, "Updates");
    row(c, version_row, "Version " + app_version,
        update ? update->message : "Install a package for your SteamOS channel to update.",
        update ? popup_x - inner_x - padding : 752);
    if (update)
        row(c, automatic_updates_row, "Automatic updates",
            "Install updates while the Frame is idle.");
    section_title(c, layout_y(page, troubleshooting_heading), "Troubleshooting");
    row(c, layout_y(page, debug_logging_row), "Debug logging",
        "Turn off after reproducing the issue to save a log.");
    row(c, layout_y(page, debug_log_row), "Debug log",
        debug_message.empty() ? "Debug logs are saved in Downloads." : debug_message,
        popup_x - inner_x - padding);
}

void Dashboard::paint_button(cairo_t *c, const Button &b) const {
    if (!button_visible(b))
        return;
    const auto action = b.action;
    const bool focus = hovered == b.action && available(b);
    const int y = button_y(b);
    if (b.page != Tab::Fixed && !row_visible(y, b.h))
        return;
    if (b.kind == Switch) {
        const bool on = action == Control::Toggle             ? enabled
                        : action == Control::Autostart        ? autostart
                        : action == Control::DebugLogging     ? debug_recording
                        : action == Control::AutomaticUpdates ? update->automatic
                        : action == Control::Pinned           ? pinned
                        : action == Control::InputToggle      ? input_enabled
                                                              : steam_shortcuts;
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
                    !available(b) ? Palette::disabled
                    : focus       ? Palette::background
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
        Canvas::color(c, !enabled            ? Palette::control
                         : hovered == action ? Palette::white
                                             : Palette::secondary);
        cairo_set_line_width(c, 2.5);
        cairo_move_to(c, x - 5, y - 2 * direction);
        cairo_line_to(c, x, y + 3 * direction);
        cairo_line_to(c, x + 5, y - 2 * direction);
        cairo_stroke(c);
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
        canvas.text(c, content_x, 66,
                    page == Tab::Tracking   ? "Tracking"
                    : page == Tab::Controls ? "Controls"
                    : page == Tab::Bindings ? "Bindings"
                                            : "App",
                    40);
        canvas.text(c, content_x, 101,
                    page == Tab::Tracking
                        ? "Automatically track your connected Steam Controller"
                        : (page == Tab::Controls   ? "Navigate Steam and your desktop"
                           : page == Tab::Bindings ? "Customize Steam Controller shortcuts"
                                                   : "Startup, updates and troubleshooting"),
                    21, Palette::muted);
    }

    cairo_save(c);
    cairo_rectangle(c, content_x, view_top, content_width, view_height);
    cairo_clip(c);
    cairo_translate(c, 0, -scroll_offset());
    if (page == Tab::Tracking)
        paint_tracking(c);
    else if (page == Tab::Controls)
        paint_controls(c);
    else if (page == Tab::Bindings)
        paint_bindings(c);
    else
        paint_app(c);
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
