#pragma once
#include "canvas.h"
#include "messages.h"
#include <algorithm>

namespace ct::ui {
enum class Tab { Tracking, Controls, Bindings, App, Fixed };
enum class Control {
    None,
    PointerAngle,
    TrackpadSensitivity,
    PopupSize,
    PopupPosition,
    PopupDismiss,
    ScrollUp,
    ScrollDown,
    BindingClose,
    BindingReset,
    BindingsReset,
    BindingsConfirmReset,
    BindingsCancelReset,
    PopupOption0,
    PopupOption1,
    PopupOption2,
    PopupOption3,
    BindingCapture0,
    BindingCapture1,
    BindingCapture2,
    BindingClear0,
    BindingClear1,
    BindingClear2,
    BindingActivation0,
    BindingActivation1,
    BindingActivation2,
    Toggle,
    Recenter,
    Acquire,
    SmoothingDown,
    SmoothingUp,
    InputToggle,
    SteamShortcuts,
    Autostart,
    Pinned,
    AutomaticUpdates,
    CheckUpdates,
    ApplyUpdate,
    DebugLogging,
    SaveDebugLog,
    Quit,
    TrackingTab,
    ControlsTab,
    BindingsTab,
    AppTab,
    EditBinding
};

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
                         recovery_hint_height = 26, recovery_hint_pitch = 23,
                         recovery_bottom = recovery_hint_y + recovery_hint_height + padding;
    static constexpr int settings_heading = recovery_bottom + padding;
    static constexpr int smoothing_row = settings_heading + section_heading_height,
                         popup_size_y = smoothing_row + row_pitch,
                         popup_position_y = popup_size_y + row_pitch;
    static constexpr int angle_row = second_row, sensitivity_row = third_row;
    static constexpr int slider_start = 856, slider_end = inner_right - 14;
    static constexpr int navigation_heading = sensitivity_row + card_height + padding,
                         shortcuts_row = navigation_heading + section_heading_height,
                         navigation_row = shortcuts_row + row_pitch,
                         keyboard_row = navigation_row + row_pitch;
    static constexpr int updates_heading = second_row + card_height + padding,
                         version_row = updates_heading + section_heading_height,
                         automatic_updates_row = version_row + row_pitch,
                         troubleshooting_heading = automatic_updates_row + card_height + padding,
                         debug_logging_row = troubleshooting_heading + section_heading_height,
                         debug_log_row = debug_logging_row + row_pitch;
    static constexpr int picker_width = 244, popup_x = inner_right - picker_width,
                         popup_w = picker_width, popup_item_h = control_height;
    static constexpr int alignment_gap = 16,
                         alignment_w = (inner_right - inner_x - alignment_gap) / 2,
                         restart_x = inner_x + alignment_w + alignment_gap;
    static constexpr int scroll_button_height = 40;
    static constexpr std::array popup_items{Control::PopupOption0, Control::PopupOption1,
                                            Control::PopupOption2, Control::PopupOption3};
    vr::IVROverlay *api;
    ct::ui::EventSink emit;
    Canvas canvas, thumbnail_canvas;
    OverlayHandle panel, thumbnail;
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
    int smoothing = 20;
    Tab page = Tab::Tracking;
    struct Slider {
        Control action;
        int row, min, max, step, value;
        std::optional<int> pending = {};
    };
    Slider pointer_angle{Control::PointerAngle, angle_row, ct::MinPointerAngle,
                         ct::MaxPointerAngle,   1,         ct::DefaultPointerAngle};
    Slider trackpad_sensitivity{Control::TrackpadSensitivity, sensitivity_row,
                                ct::MinTrackpadSensitivity,   ct::MaxTrackpadSensitivity,
                                ct::TrackpadSensitivityStep,  ct::DefaultTrackpadSensitivity};
    ct::ui::PopupSettings popup;
    Control open_dropdown = Control::None;
    float mouse_x = 0, mouse_y = 0;
    using MouseSource = std::pair<vr::TrackedDeviceIndex_t, uint32_t>;
    struct SliderDrag {
        MouseSource source;
        Slider *slider;
        int initial;
    };
    std::optional<MouseSource> mouse_source;
    std::optional<SliderDrag> slider_drag;
    std::array<double, 4> scroll{};
    ct::Bindings bindings;
    std::optional<ct::BindingAction> editing_binding;
    std::string binding_message;
    double bindings_scroll = 0;
    bool confirm_binding_reset = false, capture_pending = false;
    size_t active_slot = 0;
    CairoSurface artwork;
    Control hovered = Control::None;
    Control pressed = Control::None;
    std::string status = "Waiting for controller";
    std::string tracking_instruction;
    enum Kind { Action, Navigation, Switch, Step };
    struct Button {
        int x, y, w, h;
        Tab page;
        Kind kind;
        Control action;
        const char *label;
    };
    static constexpr Button buttons[] = {
        {content_x, second_row, content_width, card_height, Tab::Tracking, Switch, Control::Toggle,
         ""},
        {inner_x, recovery_button_y, alignment_w, control_height, Tab::Tracking, Action,
         Control::Recenter, "Realign"},
        {restart_x, recovery_button_y, alignment_w, control_height, Tab::Tracking, Action,
         Control::Acquire, "Restart tracking"},
        {942, smoothing_row + control_top, control_height, control_height, Tab::Tracking, Step,
         Control::SmoothingDown, "-"},
        {inner_right - control_height, smoothing_row + control_top, control_height, control_height,
         Tab::Tracking, Step, Control::SmoothingUp, "+"},
        {content_x, first_row, content_width, card_height, Tab::Controls, Switch,
         Control::InputToggle, ""},
        {content_x, shortcuts_row, content_width, card_height, Tab::Controls, Switch,
         Control::SteamShortcuts, ""},
        {content_x, first_row, content_width, card_height, Tab::App, Switch, Control::Autostart,
         ""},
        {content_x, second_row, content_width, card_height, Tab::App, Switch, Control::Pinned, ""},
        {content_x, automatic_updates_row, content_width, card_height, Tab::App, Switch,
         Control::AutomaticUpdates, ""},
        {popup_x, version_row + control_top, picker_width, control_height, Tab::App, Action,
         Control::CheckUpdates, "Check for updates"},
        {popup_x, version_row + control_top, picker_width, control_height, Tab::App, Action,
         Control::ApplyUpdate, "Install update"},
        {content_x, debug_logging_row, content_width, card_height, Tab::App, Switch,
         Control::DebugLogging, ""},
        {popup_x, debug_log_row + control_top, picker_width, control_height, Tab::App, Action,
         Control::SaveDebugLog, "Save log"},
        {16, 140, 224, 64, Tab::Fixed, Navigation, Control::TrackingTab, "Tracking"},
        {16, 212, 224, 64, Tab::Fixed, Navigation, Control::ControlsTab, "Controls"},
        {16, 284, 224, 64, Tab::Fixed, Navigation, Control::BindingsTab, "Bindings"},
        {16, 356, 224, 64, Tab::Fixed, Navigation, Control::AppTab, "App"},
        {976, 740, 200, 44, Tab::Fixed, Action, Control::Quit, "Exit app"}};
    explicit Dashboard(vr::IVROverlay *overlay, EventSink events,
                       const std::filesystem::path &root = {});
    void initialize();
    bool accept(const ct::ui::Command &command);
    void set_instruction(std::string_view instruction);
    void show_input_state(bool enabled, std::string_view state);
    const std::string &tracking_status() const {
        return status_attention || tracking_instruction.empty() ? status : tracking_instruction;
    }
    int dropdown_y(Control dropdown) const;
    int dropdown_count(Control dropdown) const;
    int dropdown_top() const;
    static constexpr std::array binding_group_start{0, 2, 3, 7};
    static constexpr std::array binding_group_label{"Tracking", "UI Control",
                                                    "Navigation and Typing", "Steam Shortcuts"};
    static constexpr std::array<const char *, ct::BindingSlots> slot_labels{"Primary", "Alternate",
                                                                            "Second alternate"};
    static constexpr std::array capture_slot{Control::BindingCapture0, Control::BindingCapture1,
                                             Control::BindingCapture2};
    static constexpr std::array clear_slot{Control::BindingClear0, Control::BindingClear1,
                                           Control::BindingClear2};
    static constexpr std::array activation_dropdowns{
        Control::BindingActivation0, Control::BindingActivation1, Control::BindingActivation2};
    static constexpr int back_binding_x = content_x, back_binding_y = 38, back_binding_w = 264;
    bool editable_activation() const;
    static std::optional<size_t> activation_slot(Control action) {
        const auto it = std::find(activation_dropdowns.begin(), activation_dropdowns.end(), action);
        if (it != activation_dropdowns.end())
            return size_t(it - activation_dropdowns.begin());
        return {};
    }
    int binding_edit_row(size_t slot) const;
    static constexpr int bindings_row(size_t index) {
        int y = first_row + int(index) * row_pitch;
        for (auto section : binding_group_start) {
            if (index < size_t(section))
                break;
            y += section_heading_height + (section ? card_gap : 0);
        }
        return y;
    }
    int bindings_last_row() const;
    static constexpr Button back_button{back_binding_x,        back_binding_y,    back_binding_w,
                                        control_height,        Tab::Fixed,        Action,
                                        Control::BindingClose, "Back to Bindings"};
    template <class Visit> void visit_buttons(Tab tab, Visit visit) const;
    void cancel_binding_capture();
    void close_binding_editor();
    bool binding_action(Control action);
    int recovery_extra_height() const;
    int scroll_limit(Tab tab) const;
    int scroll_offset() const;
    int layout_y(Tab tab, int y) const;
    int button_y(const Button &button) const;
    bool row_visible(int y, int h = card_height) const;
    bool button_visible(const Button &button) const;
    Control hit(float x, float y) const;
    bool available(const Button &button) const;
    void sync_slider(Slider &slider, int value);
    void adjust_slider(float x);
    void finish_slider_drag();
    void cancel_pointer();
    bool select_popup(Control action);
    void scroll_by(double distance);
    Control pointer(const vr::VREvent_t &event);
    void events();
    void card(cairo_t *c, int y, uint32_t ink = Palette::card) const;
    void row(cairo_t *c, int y, const std::string &title, const std::string &description,
             int text_width = 752) const;
    void paint_dropdown(cairo_t *c, Control dropdown, const char *title, const char *value,
                        const std::string &description = {}) const;
    void paint_popup_menu(cairo_t *c) const;
    void paint_tracking(cairo_t *c) const;
    void section_title(cairo_t *c, int y, const char *label) const;
    void paint_slider(cairo_t *c, const Slider &slider, const std::string &label) const;
    void paint_controls(cairo_t *c) const;
    std::string binding_text(ct::BindingAction action, bool include_activation = false) const;
    void paint_bindings(cairo_t *c) const;
    void paint_app(cairo_t *c) const;
    void paint_button(cairo_t *c, const Button &b) const;
    void paint_scrollbar(cairo_t *c) const;
    void paint(cairo_t *c) const;
    void render(bool head_valid, bool dashboard_visible);
};
} // namespace ct::ui
