#pragma once
#include <cairo/cairo.h>
#include <cstdlib>
#include <fontconfig/fontconfig.h>
#include "button_glyphs.h"
#include "ui/messages.h"

struct Dashboard {
    static constexpr int width = 1200, height = 800;
    static constexpr int padding = 24, content_x = 256 + padding, content_right = width - padding;
    static constexpr int content_width = content_right - content_x;
    // Use Motion Smoothing's card, spacing and control dimensions on each tab.
    static constexpr int card_height = 96, card_gap = 12, row_pitch = card_height + card_gap;
    static constexpr int view_top = 136, footer_y = 724, view_bottom = footer_y - card_gap;
    static constexpr int view_height = view_bottom - view_top, control_height = 58;
    static constexpr int control_top = (card_height - control_height) / 2;
    static constexpr int inner_x = content_x + padding, inner_right = content_right - padding;
    static constexpr int first_row = view_top, second_row = first_row + row_pitch,
                         third_row = second_row + row_pitch;
    static constexpr int section_heading_height = 34;
    static constexpr int recovery_row = third_row, recovery_button_y = recovery_row + padding,
                         recovery_hint_y = recovery_button_y + control_height + card_gap,
                         recovery_hint_height = 26,
                         recovery_bottom = recovery_hint_y + recovery_hint_height + padding;
    static constexpr int settings_heading = recovery_bottom + padding;
    static constexpr int smoothing_row = settings_heading + section_heading_height,
                         popup_size_y = smoothing_row + row_pitch,
                         popup_position_y = popup_size_y + row_pitch;
    static constexpr int angle_row = third_row, angle_start = 856, angle_end = inner_right - 14;
    static constexpr int navigation_heading = angle_row + card_height + padding,
                         navigation_row = navigation_heading + section_heading_height,
                         keyboard_row = navigation_row + row_pitch,
                         shortcuts_row = keyboard_row + card_height + padding;
    static constexpr int updates_heading = second_row + card_height + padding,
                         version_row = updates_heading + section_heading_height,
                         automatic_updates_row = version_row + row_pitch,
                         troubleshooting_heading = automatic_updates_row + card_height + padding,
                         debug_logging_row = troubleshooting_heading + section_heading_height,
                         debug_log_row = debug_logging_row + row_pitch;
    static constexpr char angle_slider[] = "pointer_angle";
    static constexpr int picker_width = 244, popup_x = inner_right - picker_width,
                         popup_w = picker_width, popup_item_h = control_height;
    static constexpr int alignment_gap = 16,
                         alignment_w = (inner_right - inner_x - alignment_gap) / 2,
                         restart_x = inner_x + alignment_w + alignment_gap;
    static constexpr int scroll_button_height = 40;
    static constexpr char size_dropdown[] = "popup_size", position_dropdown[] = "popup_position",
                          popup_dismiss[] = "popup_dismiss", scroll_up[] = "scroll_up",
                          scroll_down[] = "scroll_down";
    static constexpr std::array popup_items{"popup_option_0", "popup_option_1", "popup_option_2",
                                            "popup_option_3"};
    vr::IVROverlay *api;
    ct::ui::EventSink emit;
    vr::VROverlayHandle_t panel = 0, thumbnail = 0;
    GLuint texture = 0, icon = 0;
    bool dirty = true, submitted = false, icon_ready = false, enabled = false;
    bool gamepad_connected = false;
    bool status_attention = false;
    bool autostart = true, input_enabled = false, pinned = true, show_requested = false;
    bool capturing = false;
    std::string app_version = "Development";
    bool debug_recording = false, debug_available = false, debug_busy = false;
    std::string debug_message;
    std::optional<ct::ui::SoftwareUpdate> update;
    std::string input_state = "Off";
    bool steam_shortcuts = true;
    std::string pointer_label = "R4";
    int brightness = 100, smoothing = 20, page = 0, pointer_buttons = 0x80;
    int pointer_angle_deg = ct::DefaultPointerAngle;
    ct::ui::PopupSettings popup;
    const char *open_dropdown = nullptr;
    float mouse_x = 0, mouse_y = 0;
    using MouseSource = std::pair<vr::TrackedDeviceIndex_t, uint32_t>;
    struct AngleDrag {
        MouseSource source;
        int initial;
    };
    std::optional<MouseSource> mouse_source;
    std::optional<AngleDrag> angle_drag;
    std::optional<int> pending_pointer_angle;
    std::array<double, 3> scroll{};
    cairo_surface_t *artwork = nullptr;
    const char *hovered = nullptr;
    const char *pressed = nullptr;
    std::string status = "Waiting for controller";
    std::string tracking_instruction;
    enum Kind { Action, Navigation, Switch, Step };
    struct Button {
        int x, y, w, h, page;
        Kind kind;
        const char *action;
        const char *label;
    };
    static constexpr Button buttons[] = {
        {content_x, second_row, content_width, card_height, 0, Switch, "toggle", ""},
        {inner_x, recovery_button_y, alignment_w, control_height, 0, Action, "recenter", "Realign"},
        {restart_x, recovery_button_y, alignment_w, control_height, 0, Action, "acquire",
         "Restart tracking"},
        {942, smoothing_row + control_top, control_height, control_height, 0, Step,
         "smoothing_down", "-"},
        {inner_right - control_height, smoothing_row + control_top, control_height, control_height,
         0, Step, "smoothing_up", "+"},
        {content_x, first_row, content_width, card_height, 1, Switch, "input_toggle", ""},
        {popup_x, second_row + control_top, picker_width, control_height, 1, Action,
         "pointer_binding", "R4"},
        {content_x, shortcuts_row, content_width, card_height, 1, Switch, "steam_shortcuts", ""},
        {content_x, first_row, content_width, card_height, 2, Switch, "autostart", ""},
        {content_x, second_row, content_width, card_height, 2, Switch, "pinned", ""},
        {content_x, automatic_updates_row, content_width, card_height, 2, Switch,
         "automatic_updates", ""},
        {popup_x, version_row + control_top, picker_width, control_height, 2, Action,
         "check_updates", "Check for updates"},
        {popup_x, version_row + control_top, picker_width, control_height, 2, Action,
         "apply_update", "Install update"},
        {content_x, debug_logging_row, content_width, card_height, 2, Switch, "debug_logging", ""},
        {popup_x, debug_log_row + control_top, picker_width, control_height, 2, Action,
         "save_debug_log", "Save log"},
        {16, 140, 224, 64, -1, Navigation, "tracking_tab", "Tracking"},
        {16, 212, 224, 64, -1, Navigation, "controls_tab", "Controls"},
        {16, 284, 224, 64, -1, Navigation, "app_tab", "App"},
        {976, 740, 200, 44, -1, Action, "quit", "Exit app"}};
    explicit Dashboard(vr::IVROverlay *overlay, ct::ui::EventSink events,
                       const std::filesystem::path &root = {})
        : api(overlay), emit(std::move(events)) {
        // Use SteamVR's installed font, do not redistribute Valve's font files.
        const char *home = std::getenv("HOME");
        const std::string user = home ? home : "";
        for (const auto &directory :
             {std::string("/opt/steamvr/resources/webinterface/fonts/"),
              user + "/.local/share/Steam/steamapps/common/SteamVR/resources/webinterface/fonts/"})
            for (const auto &name : {"motiva-sans-regular.ttf", "motiva-sans-bold.ttf"}) {
                const auto path = directory + name;
                if (std::filesystem::is_regular_file(path))
                    FcConfigAppFontAddFile(nullptr,
                                           reinterpret_cast<const FcChar8 *>(path.c_str()));
            }
        artwork =
            cairo_image_surface_create_from_png((root / "assets/controller-icon.png").c_str());
        if (cairo_surface_status(artwork) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(artwork);
            artwork = nullptr;
            throw std::runtime_error("Controller Utils icon is missing or invalid");
        }
    }
    ~Dashboard() {
        for (auto handle : {thumbnail, panel})
            if (handle) {
                api->HideOverlay(handle);
                api->ClearOverlayTexture(handle);
                api->DestroyOverlay(handle);
            }
        glDeleteTextures(1, &texture);
        glDeleteTextures(1, &icon);
        if (artwork)
            cairo_surface_destroy(artwork);
    }
    void initialize() {
        check(api->CreateDashboardOverlay("org.controllerutils.frame", "Controller Utils", &panel,
                                          &thumbnail),
              "settings panel");
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, true),
              "prepare taskbar icon");
        check(api->SetOverlayWidthInMeters(panel, 1.6f), "settings size");
        const vr::HmdVector2_t scale{float(width), float(height)};
        check(api->SetOverlayMouseScale(panel, &scale), "settings pointer scale");
        check(api->SetOverlayInputMethod(panel, vr::VROverlayInputMethod_Mouse),
              "settings pointer");
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true),
              "settings scroll events");
        const vr::VRTextureBounds_t bounds{0, 1, 1, 0};
        check(api->SetOverlayTextureBounds(panel, &bounds), "settings texture bounds");
        const vr::VRTextureBounds_t icon_bounds{0, 0, 1, 1};
        check(api->SetOverlayTextureBounds(thumbnail, &icon_bounds), "settings icon bounds");
        // Steam requests thumbnail metrics at app registration, including while the headset is
        // asleep.
        auto image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 128, 128);
        auto c = cairo_create(image);
        // Steam's taskbar reads thumbnail pixels without applying the overlay texture bounds.
        cairo_translate(c, 0, 128);
        cairo_scale(c, 1, -1);
        draw_icon(c, 8, 8, 112);
        upload(icon, thumbnail, image);
        cairo_destroy(c);
        cairo_surface_destroy(image);
    }
    bool accept(const ct::ui::Command &command) {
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
        const auto next = std::get_if<ct::ui::Status>(&command);
        if (!next)
            return false;
        if (next->gamepad_connected) {
            dirty |= gamepad_connected != *next->gamepad_connected;
            gamepad_connected = *next->gamepad_connected;
        }
        if (next->status_attention) {
            dirty |= status_attention != *next->status_attention;
            status_attention = *next->status_attention;
        }
        dirty |= next->message != status || next->enabled != enabled ||
                 brightness != next->brightness || smoothing != next->smoothing;
        dirty |= autostart != next->autostart || pointer_buttons != next->pointer_buttons ||
                 pinned != next->pinned;
        if (panel && icon_ready && pinned != next->pinned)
            check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, !next->pinned),
                  "taskbar pin");
        status = next->message;
        enabled = next->enabled;
        brightness = int(next->brightness);
        smoothing = int(next->smoothing);
        if (pending_pointer_angle == next->pointer_angle_deg)
            pending_pointer_angle.reset();
        if (!angle_drag && !pending_pointer_angle) {
            dirty |= pointer_angle_deg != next->pointer_angle_deg;
            pointer_angle_deg = next->pointer_angle_deg;
        }
        dirty |= popup != next->popup;
        popup = next->popup;
        autostart = next->autostart;
        pointer_buttons = next->pointer_buttons;
        pinned = next->pinned;
        dirty |= pointer_label != next->pointer_label || capturing != next->binding_capture;
        pointer_label = next->pointer_label;
        capturing = next->binding_capture;
        dirty |= steam_shortcuts != next->steam_shortcuts;
        steam_shortcuts = next->steam_shortcuts;
        dirty |=
            bool(update) != bool(next->update) ||
            (update && next->update &&
             (update->automatic != next->update->automatic || update->busy != next->update->busy ||
              update->ready != next->update->ready || update->message != next->update->message));
        const bool reflow = bool(update) != bool(next->update);
        update = next->update;
        if (reflow) {
            scroll[2] = std::min(scroll[2], double(scroll_limit(2)));
            if (page == 2) {
                pressed = nullptr;
                hovered = hit(mouse_x, mouse_y);
            }
        }
        return true;
    }
    void tracking_feedback(const ct::ui::Feedback &feedback) {
        const bool instruct =
            feedback.active && (feedback.state == "palm" || feedback.state == "realign" ||
                                feedback.state == "restart");
        auto next = instruct ? ButtonGlyphs::chords(feedback.message) : std::string{};
        dirty |= tracking_instruction != next;
        tracking_instruction = std::move(next);
    }
    const std::string &tracking_status() const {
        return status_attention || tracking_instruction.empty() ? status : tracking_instruction;
    }
    int dropdown_y(const char *dropdown) const {
        return dropdown == size_dropdown ? popup_size_y : popup_position_y;
    }
    int dropdown_count(const char *dropdown) const {
        return dropdown == size_dropdown ? ct::ui::popup_size_labels.size()
                                         : ct::ui::popup_position_labels.size();
    }
    int dropdown_top() const {
        const int button_top = dropdown_y(open_dropdown) + control_top;
        const int menu_height = dropdown_count(open_dropdown) * popup_item_h;
        const int offset = scroll_offset();
        const int above = button_top - card_gap - menu_height;
        if (above >= view_top + offset)
            return above;
        return std::min(button_top + control_height + card_gap, view_bottom + offset - menu_height);
    }
    int scroll_limit(int tab) const {
        const int last = tab == 0   ? popup_position_y
                         : tab == 1 ? shortcuts_row
                                    : debug_log_row - troubleshooting_shift();
        return std::max(0, last + card_height + card_gap - view_bottom);
    }
    int scroll_offset() const {
        return int(std::lround(std::clamp(scroll[page], 0., double(scroll_limit(page)))));
    }
    int troubleshooting_shift() const {
        return update ? 0 : row_pitch;
    }
    int button_y(const Button &button) const {
        return button.page == 2 && button.y >= debug_logging_row
                   ? button.y - troubleshooting_shift()
                   : button.y;
    }
    bool button_visible(const Button &button) const {
        const std::string_view action = button.action;
        if (action == "automatic_updates")
            return bool(update);
        if (action == "check_updates" || action == "apply_update")
            return update && update->ready == (action == "apply_update");
        return true;
    }
    const char *hit(float x, float y) const {
        if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x >= width || y < 0 || y >= height)
            return nullptr;
        const bool in_view = y >= view_top && y < view_bottom && x >= content_x;
        const float content_y = y + scroll_offset();
        if (page == 0) {
            if (in_view && x >= popup_x && x < popup_x + popup_w) {
                if (open_dropdown && content_y >= dropdown_top() &&
                    content_y < dropdown_top() + dropdown_count(open_dropdown) * popup_item_h)
                    return popup_items[int(content_y - dropdown_top()) / popup_item_h];
                if (content_y >= popup_size_y + control_top &&
                    content_y < popup_size_y + control_top + control_height)
                    return size_dropdown;
                if (content_y >= popup_position_y + control_top &&
                    content_y < popup_position_y + control_top + control_height)
                    return position_dropdown;
            }
            if (open_dropdown)
                return popup_dismiss;
        }
        if (in_view && x >= content_right && scroll_limit(page)) {
            if (scroll_offset() > 0 && y < view_top + scroll_button_height)
                return scroll_up;
            if (scroll_offset() < scroll_limit(page) && y >= view_bottom - scroll_button_height)
                return scroll_down;
        }
        if (in_view && page == 1 && x >= angle_start - 14 && x <= angle_end + 14 &&
            content_y >= angle_row && content_y < angle_row + card_height)
            return angle_slider;
        for (const auto &b : buttons) {
            const float by = b.page == -1 ? y : content_y;
            const int top = button_y(b);
            if ((b.page == -1 || (in_view && b.page == page)) && available(b) && x >= b.x &&
                x < b.x + b.w && by >= top && by < top + b.h)
                return b.action;
        }
        return nullptr;
    }
    bool available(const Button &button) const {
        if (!button_visible(button))
            return false;
        const std::string_view action = button.action;
        if (action == "recenter" || action == "acquire")
            return enabled && gamepad_connected;
        if (action == "smoothing_down")
            return smoothing > 0;
        if (action == "smoothing_up")
            return smoothing < 150;
        if (action == "debug_logging" || action == "save_debug_log")
            return !debug_busy && (action == "debug_logging" || debug_available);
        if (action == "check_updates" || action == "apply_update")
            return !update->busy;
        return true;
    }
    void adjust_pointer_angle(float x) {
        if (!std::isfinite(x))
            return;
        const float ratio = (std::clamp(x, float(angle_start), float(angle_end)) - angle_start) /
                            (angle_end - angle_start);
        const int degrees =
            ct::MinPointerAngle + std::lround(ratio * (ct::MaxPointerAngle - ct::MinPointerAngle));
        if (degrees != pointer_angle_deg) {
            pointer_angle_deg = degrees;
            dirty = true;
        }
    }
    void finish_angle_drag() {
        if (!angle_drag)
            return;
        const int initial = angle_drag->initial;
        angle_drag.reset();
        // The same native pose drives the laser and its hit test. Leave its pitch in place
        // while previewing the value, then publish the final selection when capture ends.
        if (pointer_angle_deg != initial) {
            pending_pointer_angle = pointer_angle_deg;
            emit(ct::ui::PointerAngle{pointer_angle_deg});
        }
    }
    void cancel_pointer() {
        finish_angle_drag();
        dirty |= hovered != nullptr || pressed != nullptr || open_dropdown != nullptr;
        hovered = pressed = open_dropdown = nullptr;
        mouse_source.reset();
    }
    bool select_popup(const char *action) {
        if (action == size_dropdown || action == position_dropdown) {
            open_dropdown = open_dropdown == action ? nullptr : action;
        } else if (open_dropdown) {
            auto next = popup;
            const auto item = std::find(popup_items.begin(), popup_items.end(), action);
            if (item != popup_items.end()) {
                const auto index = item - popup_items.begin();
                if (open_dropdown == size_dropdown)
                    next.size = ct::ui::PopupSize(index);
                else
                    next.position = ct::ui::PopupPosition(index);
            }
            open_dropdown = nullptr;
            if (next != popup) {
                popup = next;
                emit(ct::ui::PopupChanged{popup});
            }
        } else
            return false;
        hovered = nullptr;
        dirty = true;
        return true;
    }
    void scroll_by(double distance) {
        if (!std::isfinite(distance) || pressed == angle_slider)
            return;
        const int previous = scroll_offset();
        scroll[page] = std::clamp(scroll[page] + distance, 0., double(scroll_limit(page)));
        if (scroll_offset() == previous)
            return;
        pressed = open_dropdown = nullptr;
        hovered = hit(mouse_x, mouse_y);
        dirty = true;
    }
    const char *pointer(const vr::VREvent_t &event) {
        const auto type = event.eventType;
        if (type == vr::VREvent_FocusLeave || type == vr::VREvent_Modal_Cancel ||
            type == vr::VREvent_OverlayHidden || type == vr::VREvent_DashboardDeactivated) {
            if (type != vr::VREvent_FocusLeave || !angle_drag ||
                event.trackedDeviceIndex == vr::k_unTrackedDeviceIndexInvalid ||
                event.trackedDeviceIndex == angle_drag->source.first)
                cancel_pointer();
            return nullptr;
        }
        if (type == vr::VREvent_ScrollDiscrete || type == vr::VREvent_ScrollSmooth) {
            const double rate = type == vr::VREvent_ScrollSmooth ? .35 : 1.;
            scroll_by(-event.data.scroll.ydelta * row_pitch * rate);
            return nullptr;
        }
        if (type != vr::VREvent_MouseMove && type != vr::VREvent_MouseButtonDown &&
            type != vr::VREvent_MouseButtonUp)
            return nullptr;
        const MouseSource source{event.trackedDeviceIndex, event.data.mouse.cursorIndex};
        if (angle_drag && angle_drag->source != source)
            return nullptr;
        if (event.eventType == vr::VREvent_MouseMove) {
            // OpenVR supplies panel coordinates, the texture flip is not an input transform.
            mouse_x = event.data.mouse.x;
            mouse_y = event.data.mouse.y;
            mouse_source = source;
            const auto next = hit(mouse_x, mouse_y);
            dirty |= next != hovered;
            hovered = next;
            if (angle_drag)
                adjust_pointer_angle(mouse_x);
        } else if (type == vr::VREvent_MouseButtonDown &&
                   event.data.mouse.button == vr::VRMouseButton_Left && !angle_drag) {
            if (mouse_source != source) {
                mouse_x = event.data.mouse.x;
                mouse_y = event.data.mouse.y;
                hovered = hit(mouse_x, mouse_y);
                mouse_source = source;
            }
            pressed = hovered;
            dirty |= pressed != nullptr;
            if (pressed == angle_slider) {
                angle_drag = AngleDrag{source, pointer_angle_deg};
                adjust_pointer_angle(mouse_x);
            }
        } else if (type == vr::VREvent_MouseButtonUp &&
                   event.data.mouse.button == vr::VRMouseButton_Left) {
            finish_angle_drag();
            const auto action = pressed == hovered && pressed != angle_slider ? hovered : nullptr;
            dirty |= pressed != nullptr;
            pressed = nullptr;
            if (action == scroll_up || action == scroll_down) {
                scroll_by(action == scroll_up ? -row_pitch : row_pitch);
                return nullptr;
            }
            return action && !select_popup(action) ? action : nullptr;
        }
        return nullptr;
    }
    void events() {
        vr::VREvent_t event{};
        for (int count = 0; count < 64 && api->PollNextOverlayEvent(panel, &event, sizeof(event));
             ++count) {
            if (const auto action = pointer(event)) {
                if (std::string(action) == "tracking_tab" ||
                    std::string(action) == "controls_tab" || std::string(action) == "app_tab") {
                    page = std::string(action) == "tracking_tab"
                               ? 0
                               : (std::string(action) == "controls_tab" ? 1 : 2);
                    cancel_pointer();
                    dirty = true;
                } else
                    emit(ct::ui::Action{action});
            }
        }
    }
    static void color(cairo_t *c, uint32_t value) {
        cairo_set_source_rgb(c, ((value >> 16) & 255) / 255., ((value >> 8) & 255) / 255.,
                             (value & 255) / 255.);
    }
    static void rectangle(cairo_t *c, double x, double y, double w, double h, uint32_t value) {
        color(c, value);
        cairo_rectangle(c, x, y, w, h);
        cairo_fill(c);
    }
    static void rounded_path(cairo_t *c, double x, double y, double w, double h, double radius) {
        constexpr double quarter = 1.5707963267948966;
        cairo_new_sub_path(c);
        cairo_arc(c, x + w - radius, y + radius, radius, -quarter, 0);
        cairo_arc(c, x + w - radius, y + h - radius, radius, 0, quarter);
        cairo_arc(c, x + radius, y + h - radius, radius, quarter, 2 * quarter);
        cairo_arc(c, x + radius, y + radius, radius, 2 * quarter, 3 * quarter);
        cairo_close_path(c);
    }
    static void text(cairo_t *c, double x, double y, const std::string &value, double size = 26,
                     uint32_t ink = 0xdcdedf) {
        color(c, ink);
        ButtonGlyphs::instance().layout(c, value, size, true, x, y, ink);
    }
    static void centered(cairo_t *c, double x, double y, double w, double h,
                         const std::string &value, double size, uint32_t ink = 0xdcdedf,
                         bool left = false) {
        const auto bounds = ButtonGlyphs::instance().layout(c, value, size);
        cairo_save(c);
        cairo_rectangle(c, x, y, w, h);
        cairo_clip(c);
        text(c, std::round(x + (left ? 0 : (w - bounds.width) / 2) - bounds.x_bearing),
             std::round(y + (h - bounds.height) / 2 - bounds.y_bearing), value, size, ink);
        cairo_restore(c);
    }
    static void wrapped(cairo_t *c, double x, double y, const std::string &value, double limit,
                        int lines = 2, double size = 22, uint32_t ink = 0x8b929a,
                        double leading = 9) {
        cairo_set_font_size(c, size);
        std::string line;
        size_t start = 0;
        while (start < value.size() && lines > 0) {
            const auto end = value.find(' ', start);
            const auto word = value.substr(start, end == std::string::npos ? end : end - start);
            const auto candidate = line.empty() ? word : line + " " + word;
            const auto extents = ButtonGlyphs::instance().layout(c, candidate, size);
            if (!line.empty() && extents.x_advance > limit) {
                if (--lines == 0) {
                    line += "...";
                    break;
                }
                text(c, x, y, line, size, ink);
                y += size + leading;
                line = word;
            } else
                line = candidate;
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        cairo_save(c);
        cairo_rectangle(c, x, y - size - 2, limit, size + 12);
        cairo_clip(c);
        text(c, x, y, line, size, ink);
        cairo_restore(c);
    }
    static double pair(cairo_t *c, double x, double y, double w, double h, const std::string &title,
                       const std::string &description, double title_size = 27,
                       double description_size = 20, uint32_t title_ink = 0xdcdedf,
                       uint32_t description_ink = 0x8b929a, double gap = 10,
                       int description_lines = 2, double leading = 9) {
        auto layer = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, nullptr);
        auto label = cairo_create(layer);
        cairo_set_font_face(label, cairo_get_font_face(c));
        text(label, 0, 0, title, title_size, title_ink);
        const auto heading = ButtonGlyphs::instance().layout(label, title, title_size);
        const auto detail = ButtonGlyphs::instance().layout(label, description, description_size);
        wrapped(label, 0, heading.y_bearing + heading.height + gap - detail.y_bearing, description,
                w, description_lines, description_size, description_ink, leading);
        double left = 0, top = 0, ink_width = 0, ink_height = 0;
        cairo_recording_surface_ink_extents(layer, &left, &top, &ink_width, &ink_height);
        const double dy = std::round(y + (h - ink_height) / 2 - top);
        cairo_save(c);
        cairo_rectangle(c, x, y, w, h);
        cairo_clip(c);
        cairo_set_source_surface(c, layer, x - left, dy);
        cairo_paint(c);
        cairo_restore(c);
        cairo_destroy(label);
        cairo_surface_destroy(layer);
        return dy + heading.y_bearing + heading.height / 2;
    }
    void card(cairo_t *c, int y, uint32_t ink = 0x23262e) const {
        rectangle(c, content_x, y, content_width, card_height, ink);
    }
    void row(cairo_t *c, int y, const std::string &title, const std::string &description,
             int text_width = 752) const {
        bool focus = false;
        for (const auto &b : buttons)
            if (b.page == page && button_y(b) == y && b.kind == Switch && available(b))
                focus = hovered == b.action;
        card(c, y, focus ? 0xffffff : 0x23262e);
        if (description.empty())
            centered(c, inner_x, y, text_width, card_height, title, 27, focus ? 0x0e141b : 0xdcdedf,
                     true);
        else
            pair(c, inner_x, y, text_width, card_height, title, description, 27, 20,
                 focus ? 0x0e141b : 0xdcdedf, focus ? 0x3d4450 : 0x8b929a);
    }
    void draw_icon(cairo_t *c, double x, double y, double size) const {
        const double w = cairo_image_surface_get_width(artwork),
                     h = cairo_image_surface_get_height(artwork);
        const double scale = size / std::max(w, h);
        cairo_save(c);
        cairo_translate(c, x + (size - w * scale) / 2, y + (size - h * scale) / 2);
        cairo_scale(c, scale, scale);
        cairo_set_source_surface(c, artwork, 0, 0);
        cairo_paint(c);
        cairo_restore(c);
    }
    void upload(GLuint &target, vr::VROverlayHandle_t handle, cairo_surface_t *image) {
        if (!target)
            glGenTextures(1, &target);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, target);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        cairo_surface_flush(image);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, cairo_image_surface_get_width(image),
                     cairo_image_surface_get_height(image), 0, GL_BGRA, GL_UNSIGNED_BYTE,
                     cairo_image_surface_get_data(image));
        glFinish();
        if (glGetError() != GL_NO_ERROR)
            throw std::runtime_error("settings GPU upload failed");
        const vr::Texture_t value{reinterpret_cast<void *>(uintptr_t(target)),
                                  vr::TextureType_OpenGL, vr::ColorSpace_Auto};
        check(api->SetOverlayTexture(handle, &value), "settings GPU texture");
    }
    void paint_dropdown(cairo_t *c, const char *dropdown, const char *title,
                        const char *value) const {
        const int y = dropdown_y(dropdown);
        row(c, y, title, "", popup_x - inner_x - padding);
        const bool focus = hovered == dropdown;
        rectangle(c, popup_x, y + control_top, popup_w, control_height,
                  focus ? 0xffffff : (open_dropdown == dropdown ? 0x516071 : 0x3d4450));
        const uint32_t ink = focus ? 0x0e141b : 0xdcdedf;
        centered(c, popup_x + padding, y, popup_w - 2 * padding - 20, card_height, value, 24, ink,
                 true);
        const double cx = popup_x + popup_w - padding, cy = y + card_height / 2.;
        const int direction = open_dropdown == dropdown && dropdown_top() < y ? -1 : 1;
        color(c, ink);
        cairo_set_line_width(c, 2.5);
        cairo_move_to(c, cx - 7, cy - 3 * direction);
        cairo_line_to(c, cx, cy + 4 * direction);
        cairo_line_to(c, cx + 7, cy - 3 * direction);
        cairo_stroke(c);
    }
    void paint_popup_menu(cairo_t *c) const {
        const bool size = open_dropdown == size_dropdown;
        const auto top = dropdown_top();
        const auto count = dropdown_count(open_dropdown);
        cairo_save(c);
        rounded_path(c, popup_x, top, popup_w, count * popup_item_h, 8);
        cairo_clip(c);
        for (int i = 0; i < count; ++i) {
            const bool selected = size ? i == int(popup.size) : i == int(popup.position);
            const bool focus = hovered == popup_items[i];
            const int y = top + i * popup_item_h;
            rectangle(c, popup_x, y, popup_w, popup_item_h,
                      focus ? 0xffffff : (selected ? 0x3d4450 : 0x23262e));
            if (selected && !focus)
                rectangle(c, popup_x, y, 4, popup_item_h, 0x1a9fff);
            centered(c, popup_x + padding, y, popup_w - 2 * padding, popup_item_h,
                     size ? ct::ui::popup_size_labels[i] : ct::ui::popup_position_labels[i], 23,
                     focus ? 0x0e141b : 0xdcdedf, true);
        }
        cairo_restore(c);
    }
    void paint_tracking(cairo_t *c) const {
        card(c, first_row);
        if (status_attention)
            rectangle(c, content_x, first_row, 4, card_height, 0xe9b04c);
        pair(c, inner_x, first_row, content_width - 2 * padding, card_height,
             status_attention ? "Needs attention" : "Tracking status", tracking_status(), 25, 18,
             status_attention ? 0xe9b04c : 0xdcdedf, 0xb8bcbf, 8, 3, 3);
        row(c, second_row, "Enable tracking", "");
        rectangle(c, content_x, recovery_row, content_width, recovery_bottom - recovery_row,
                  0x23262e);
        centered(c, inner_x, recovery_hint_y, alignment_w, recovery_hint_height,
                 "Hold [View] + [Menu] for 1 second.", 19, 0x8b929a);
        centered(c, restart_x, recovery_hint_y, alignment_w, recovery_hint_height,
                 "Hold [View] + [Menu] for 5 seconds.", 19, 0x8b929a);

        section_title(c, settings_heading, "Settings");
        row(c, smoothing_row, "Motion smoothing",
            "Softens position corrections when the LED returns.", 614);
        centered(c, 1000, smoothing_row, 94, card_height, std::to_string(smoothing) + " ms", 22);
        paint_dropdown(c, size_dropdown, "Popup size", ct::ui::popup_size_labels[int(popup.size)]);
        paint_dropdown(c, position_dropdown, "Popup position",
                       ct::ui::popup_position_labels[int(popup.position)]);
    }
    static void section_title(cairo_t *c, int y, const char *label) {
        text(c, content_x, y + 22, label, 25, 0xb8bcbf);
    }
    void paint_controls(cairo_t *c) const {
        row(c, first_row, "Control Steam UI",
            input_enabled ? input_state
                          : "Press " + ButtonGlyphs::binding(pointer_label) +
                                " or use this switch to turn on.");
        row(c, second_row, "Toggle shortcut",
            "Press once to turn both aiming and the pad cursor on or off.",
            popup_x - inner_x - padding);
        row(c, angle_row, "Pointer angle", "Adjusts the aim for the laser and pad cursor.", 528);
        const double knob = angle_start + (angle_end - angle_start) *
                                              double(pointer_angle_deg - ct::MinPointerAngle) /
                                              (ct::MaxPointerAngle - ct::MinPointerAngle);
        const auto angle_label = std::to_string(std::abs(pointer_angle_deg)) + "°" +
                                 (pointer_angle_deg < 0   ? " down"
                                  : pointer_angle_deg > 0 ? " up"
                                                          : "");
        centered(c, angle_start, angle_row + 8, angle_end - angle_start, 38, angle_label, 22);
        const int track_y = angle_row + 62;
        rectangle(c, angle_start, track_y - 3, angle_end - angle_start, 6, 0x67707b);
        rectangle(c, angle_start, track_y - 3, knob - angle_start, 6, 0x1a9fff);
        color(c, hovered == angle_slider || pressed == angle_slider ? 0xffffff : 0xdcdedf);
        cairo_arc(c, knob, track_y, 11, 0, 6.283185307);
        cairo_fill(c);
        section_title(c, navigation_heading, "Navigation and typing");
        card(c, navigation_row);
        const auto tip = [&](int line, const char *label, const char *description) {
            const int y = navigation_row + 9 + 26 * line;
            centered(c, inner_x, y, 170, 26, label, 22, 0xdcdedf, true);
            centered(c, inner_x + 176, y, inner_right - inner_x - 176, 26, description, 20,
                     0xb8bcbf, true);
        };
        tip(0, "Point or swipe",
            "Aim the controller. Swipe [RightPad] for a cursor. Lift to aim again.");
        tip(1, "Click", "[R2] or [RightPadClick] to click. [L2] to right-click.");
        tip(2, "Scroll", "[RightStick] or [LeftPad] to scroll.");
        row(c, keyboard_row, "Keyboard",
            "Press [Steam] + [X]. Look at keys, touch pads to type. Lift both to aim.");
        row(c, shortcuts_row, "[Steam] shortcuts",
            "Recenter, take screenshots, and control passthrough.");
    }
    void paint_app(cairo_t *c) const {
        row(c, first_row, "Run at startup", "Start Controller Utils automatically with SteamVR.");
        row(c, second_row, "Pin to taskbar", "Keep the controller icon in Steam's bottom bar.");
        section_title(c, updates_heading, "Updates");
        row(c, version_row, "Version " + app_version,
            update ? update->message : "Install a package for your SteamOS channel to update.",
            update ? popup_x - inner_x - padding : 752);
        if (update)
            row(c, automatic_updates_row, "Automatic updates",
                "Install updates while the Frame is idle.");
        const int shift = troubleshooting_shift();
        section_title(c, troubleshooting_heading - shift, "Troubleshooting");
        row(c, debug_logging_row - shift, "Debug logging",
            "Turn off after reproducing the issue to save a log.");
        row(c, debug_log_row - shift, "Debug log",
            debug_message.empty() ? "Debug logs are saved in Downloads." : debug_message,
            popup_x - inner_x - padding);
    }
    void paint_button(cairo_t *c, const Button &b) const {
        if (!button_visible(b))
            return;
        const std::string_view action = b.action;
        const bool focus = hovered == b.action && available(b);
        const int y = button_y(b);
        if (b.kind == Switch) {
            const bool on = action == "toggle"              ? enabled
                            : action == "autostart"         ? autostart
                            : action == "debug_logging"     ? debug_recording
                            : action == "automatic_updates" ? update->automatic
                            : action == "pinned"            ? pinned
                            : action == "input_toggle"      ? input_enabled
                                                            : steam_shortcuts;
            const double cy = y + b.h / 2.;
            color(c, on ? 0x1a9fff : 0x67707b);
            rounded_path(c, inner_right - 72, cy - 18, 72, 36, 18);
            cairo_fill(c);
            color(c, 0xffffff);
            cairo_arc(c, on ? inner_right - 18 : inner_right - 54, cy, 13, 0, 6.283185307);
            cairo_fill(c);
            return;
        }
        const bool selected = (action == "tracking_tab" && page == 0) ||
                              (action == "controls_tab" && page == 1) ||
                              (action == "app_tab" && page == 2);
        rectangle(c, b.x, y, b.w, b.h,
                  focus ? (pressed == b.action ? 0xb8bcbf : 0xffffff)
                        : (selected || b.kind != Navigation ? 0x3d4450 : 0x1b2029));
        if (selected && !focus)
            rectangle(c, b.x, y, 4, b.h, 0x1a9fff);
        std::string label = b.label;
        if (action == "pointer_binding")
            label = capturing ? "Press a button..." : ButtonGlyphs::binding(pointer_label);
        const double size = b.kind == Step ? 30 : action == "quit" ? 21 : 24;
        const int inset = b.kind == Navigation ? padding : card_gap;
        centered(c, b.x + inset, y, b.w - 2 * inset, b.h, label, size,
                 !available(b) ? 0x67707b
                 : focus       ? 0x0e141b
                               : 0xffffff,
                 b.kind == Navigation);
    }
    void paint_scrollbar(cairo_t *c) const {
        const int limit = scroll_limit(page), offset = scroll_offset();
        if (!limit)
            return;
        const int rail_top = view_top + scroll_button_height,
                  span = view_height - 2 * scroll_button_height;
        const double thumb = span * double(view_height) / (view_height + limit);
        const double x = content_right + padding / 2.;
        rectangle(c, x - 2, rail_top, 4, span, 0x23262e);
        rectangle(c, x - 3, rail_top + (span - thumb) * offset / limit, 6, thumb, 0x67707b);
        const auto arrow = [&](int y, int direction, bool enabled, const char *action) {
            color(c, !enabled ? 0x3d4450 : hovered == action ? 0xffffff : 0xb8bcbf);
            cairo_set_line_width(c, 2.5);
            cairo_move_to(c, x - 5, y - 2 * direction);
            cairo_line_to(c, x, y + 3 * direction);
            cairo_line_to(c, x + 5, y - 2 * direction);
            cairo_stroke(c);
        };
        arrow(view_top + scroll_button_height / 2, -1, offset > 0, scroll_up);
        arrow(view_bottom - scroll_button_height / 2, 1, offset < limit, scroll_down);
    }
    cairo_surface_t *paint() const {
        auto image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        auto c = cairo_create(image);
        color(c, 0x0e141b);
        cairo_paint(c);
        rectangle(c, 0, 0, 256, height, 0x1b2029);
        cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        draw_icon(c, padding, 38, 48);
        pair(c, 88, 26, 144, 72, "Controller", "Utils", 25, 25, 0xdcdedf, 0xdcdedf, 6);
        text(c, content_x, 66, page == 0 ? "Tracking" : (page == 1 ? "Controls" : "App"), 40);
        text(c, content_x, 101,
             page == 0 ? "Automatically track your connected Steam Controller"
                       : (page == 1 ? "Navigate Steam and your desktop"
                                    : "Startup, updates and troubleshooting"),
             21, 0x8b929a);

        cairo_save(c);
        cairo_rectangle(c, content_x, view_top, content_width, view_height);
        cairo_clip(c);
        cairo_translate(c, 0, -scroll_offset());
        if (page == 0)
            paint_tracking(c);
        else if (page == 1)
            paint_controls(c);
        else
            paint_app(c);
        for (const auto &b : buttons)
            if (b.page == page)
                paint_button(c, b);
        if (page == 0 && open_dropdown)
            paint_popup_menu(c);
        cairo_restore(c);
        paint_scrollbar(c);

        rectangle(c, 256, footer_y, width - 256, 1, 0x3d4450);
        centered(c, content_x, footer_y, 640, height - footer_y, "Steam Controller for Steam Frame",
                 20, 0x8b929a, true);
        centered(c, padding, footer_y, 208, height - footer_y, app_version, 18, 0x8b929a, true);
        for (const auto &b : buttons)
            if (b.page == -1)
                paint_button(c, b);
        cairo_destroy(c);
        return image;
    }
    void render(bool head_valid) {
        if (angle_drag &&
            (!head_valid || !api->IsDashboardVisible() || !api->IsActiveDashboardOverlay(panel)))
            cancel_pointer();
        if (!icon_ready) {
            uint32_t w = 0, h = 0;
            if (!api->GetOverlayTextureSize(thumbnail, &w, &h) && w == 128 && h == 128) {
                check(api->SetOverlayFlag(panel, vr::VROverlayFlags_NoDashboardTab, !pinned),
                      "show taskbar icon");
                icon_ready = true;
            }
        }
        if (!head_valid || (!dirty && submitted))
            return;
        auto image = paint();
        upload(texture, panel, image);
        cairo_surface_destroy(image);
        if (show_requested) {
            api->ShowDashboard("org.controllerutils.frame");
            show_requested = false;
        }
        submitted = true;
        dirty = false;
    }
};
