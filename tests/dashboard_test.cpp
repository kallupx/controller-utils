#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include "ui/button_glyphs.h"
#include "ui/body_pose.h"
#include "interaction/pointer_math.h"
#include "ui/gaze.h"
#include "ui/vr.h"
#include "ui/dashboard.h"
#include "ui/alignment.h"
#include "ui/pointer.h"
#include "../driver/tip_cursor.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "fake_openvr_interfaces.h"
#include "fake_openvr_overlay.h"
#pragma GCC diagnostic pop

namespace {
template <class Widget> bool accept_text(Widget &widget, const std::string &text) {
    const auto command = ct::ui::command(ct::json::parse(text).get());
    return command && widget.accept(*command);
}
void discard(ct::ui::Event) {}
struct QueuedOverlay : ct_test::Overlay {
    std::deque<vr::VREvent_t> queue;
    bool PollNextOverlayEvent(vr::VROverlayHandle_t, vr::VREvent_t *event, uint32_t) override {
        if (queue.empty())
            return false;
        *event = queue.front();
        queue.pop_front();
        return true;
    }
};
void pointer_angle_slider() {
    // Exercise the dashboard's VR event queue with coordinates from the native pointer pose.
    QueuedOverlay overlay;
    int applied = ct::DefaultPointerAngle;
    std::vector<int> changes;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        const auto angle = std::get<ct::ui::PointerAngle>(event);
        applied = angle.degrees;
        changes.push_back(applied);
    });
    dashboard.page = 1;
    const auto sync_angle = [&](int angle) {
        assert(accept_text(
            dashboard,
            std::string(
                R"({"op":"status","message":"","pointer_label":"R4","enabled":true,"binding_capture":false,"steam_shortcuts":true,"autostart":true,"pinned":true,"brightness":100,"smoothing_ms":20,"pointer_buttons":128,"pointer_angle_deg":)") +
                std::to_string(angle) + "}"));
    };
    const auto mouse = [&](vr::EVREventType type, Dashboard::MouseSource source,
                           std::array<float, 2> point) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.trackedDeviceIndex = source.first;
        event.data.mouse = {point[0], point[1], vr::VRMouseButton_Left, source.second};
        overlay.queue.push_back(event);
        dashboard.events();
    };
    const auto cancel = [&](vr::EVREventType type, vr::TrackedDeviceIndex_t device) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.trackedDeviceIndex = device;
        overlay.queue.push_back(event);
        dashboard.events();
    };
    const auto project = [&](const ct::Matrix &body) {
        ct::TipCursor cursor;
        const auto ray = ct::multiply(body, cursor.update(body, 0, 0, 1, false, true, applied));
        const double distance = (-1 - ray[14]) / -ray[10];
        const double x = ray[12] - distance * ray[8], y = ray[13] - distance * ray[9];
        // The panel is one metre away. Its roll couples vertical ray drift into slider X.
        constexpr double sin_roll = .342020143, cos_roll = .939692621;
        return std::array{float((Dashboard::slider_start + Dashboard::slider_end) / 2. +
                                500 * (x * cos_roll + y * sin_roll)),
                          float(Dashboard::angle_row + Dashboard::card_height / 2. +
                                500 * (x * sin_roll - y * cos_roll))};
    };
    const auto hand = [](int angle) {
        auto pose = ct::TipCursor::offset(-angle);
        pose[13] = pose[14] = 0;
        return pose;
    };
    assert(dashboard.pointer_angle.value == ct::DefaultPointerAngle);
    applied = -20;
    sync_angle(applied);
    assert(dashboard.pointer_angle.value == -20);
    const std::array<Dashboard::MouseSource, 2> sources{{{3, 0}, {4, 1}}};
    for (size_t index = 0; index < sources.size(); ++index) {
        const auto source = sources[index], other = sources[1 - index];
        const int initial = applied;
        auto pose = hand(initial);
        const auto center = project(pose);
        mouse(vr::VREvent_MouseMove, source, center);
        mouse(vr::VREvent_MouseButtonDown, source, center);
        assert(dashboard.slider_drag && applied == initial && changes.size() == index);
        assert(std::abs(dashboard.pointer_angle.value) <= 1);

        pose[12] = index == 0 ? .12f : -.12f;
        const auto point = project(pose);
        mouse(vr::VREvent_MouseMove, source, point);
        const int selected = dashboard.pointer_angle.value;
        assert((index == 0 ? selected : -selected) >= 10 && std::abs(selected) < 25);
        const auto edge = std::array{float(Dashboard::slider_end), point[1]};
        mouse(vr::VREvent_MouseMove, other, edge);
        mouse(vr::VREvent_MouseButtonUp, other, edge);
        cancel(vr::VREvent_FocusLeave, other.first);
        sync_angle(initial);
        assert(dashboard.slider_drag && dashboard.pointer_angle.value == selected);
        for (int repeat = 0; repeat < 100; ++repeat) {
            const auto position = project(pose);
            assert(position == point);
            mouse(vr::VREvent_MouseMove, source, position);
            assert(applied == initial && dashboard.pointer_angle.value == selected);
        }
        mouse(vr::VREvent_MouseButtonUp, source, point);
        const auto released = project(pose);
        assert(!dashboard.slider_drag && applied == selected && changes.size() == index + 1);
        assert(std::abs(released[0] - point[0]) > 10 && std::abs(released[1] - point[1]) > 20);
        sync_angle(initial);
        assert(dashboard.pointer_angle.value == selected);
        sync_angle(selected);
        assert(!dashboard.pointer_angle.pending);
    }
    const auto mouse_pointer = Dashboard::MouseSource{vr::k_unTrackedDeviceIndexInvalid, 0};
    for (const auto type : {vr::VREvent_FocusLeave, vr::VREvent_OverlayHidden,
                            vr::VREvent_Modal_Cancel, vr::VREvent_DashboardDeactivated}) {
        const auto y = float(Dashboard::angle_row + Dashboard::card_height / 2);
        const int initial = applied;
        const auto x = float(initial < 0 ? Dashboard::slider_end : Dashboard::slider_start);
        mouse(vr::VREvent_MouseButtonDown, mouse_pointer, {x, y});
        assert(dashboard.slider_drag && applied == initial &&
               dashboard.pointer_angle.value != initial);
        const int selected = dashboard.pointer_angle.value;
        const auto count = changes.size();
        cancel(type, mouse_pointer.first);
        assert(!dashboard.slider_drag && applied == selected && changes.size() == count + 1);
        mouse(vr::VREvent_MouseButtonUp, mouse_pointer, {x, y});
        assert(changes.size() == count + 1);
        sync_angle(selected);
    }
    const auto y = float(Dashboard::angle_row + Dashboard::card_height / 2);
    const auto x = float(Dashboard::slider_end);
    mouse(vr::VREvent_MouseMove, sources[0], {x, y});
    mouse(vr::VREvent_MouseButtonDown, sources[0], {x, y});
    assert(dashboard.slider_drag);
    dashboard.render(false);
    assert(!dashboard.slider_drag && applied == ct::MaxPointerAngle);
    const std::array app_tab{100.f, 387.f};
    mouse(vr::VREvent_MouseMove, sources[1], app_tab);
    mouse(vr::VREvent_MouseButtonDown, sources[1], app_tab);
    mouse(vr::VREvent_MouseButtonUp, sources[1], app_tab);
    assert(dashboard.page == 2 && !dashboard.slider_drag);
}
void trackpad_sensitivity_slider() {
    QueuedOverlay overlay;
    std::vector<int> changes;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        const auto json = ct::ui::event_json(event);
        assert(ct::json::string(ct::json::field(json.get(), "op")) == "trackpad_sensitivity");
        changes.push_back(ct::json::integer(ct::json::field(json.get(), "percent")));
    });
    assert(dashboard.trackpad_sensitivity.value == 100);
    const auto mouse = [&](vr::EVREventType type, float x, float y, unsigned device = 3) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.trackedDeviceIndex = device;
        event.data.mouse = {x, y, vr::VRMouseButton_Left, 0};
        overlay.queue.push_back(event);
        dashboard.events();
    };
    mouse(vr::VREvent_MouseMove, 100, 245);
    mouse(vr::VREvent_MouseButtonDown, 100, 245);
    mouse(vr::VREvent_MouseButtonUp, 100, 245);
    assert(dashboard.page == 1);
    const auto sync = [&](const std::string &sensitivity) {
        assert(accept_text(
            dashboard,
            std::string(
                R"({"op":"status","message":"","pointer_label":"R4","enabled":true,"binding_capture":false,"steam_shortcuts":true,"autostart":true,"pinned":true,"brightness":100,"smoothing_ms":20,"pointer_buttons":128)") +
                sensitivity + "}"));
    };
    sync("");
    assert(dashboard.trackpad_sensitivity.value == 100);
    const float y = Dashboard::sensitivity_row + 62;
    const float start = Dashboard::slider_start, end = Dashboard::slider_end;
    const float one = start + (end - start) / 3, one_and_half = start + (end - start) * 2 / 3;
    mouse(vr::VREvent_MouseMove, one, y);
    mouse(vr::VREvent_MouseButtonDown, one, y);
    mouse(vr::VREvent_MouseMove, one_and_half, y);
    mouse(vr::VREvent_MouseButtonUp, one_and_half, y, 4);
    sync("");
    assert(dashboard.trackpad_sensitivity.value == 150 && changes.empty());
    mouse(vr::VREvent_MouseButtonUp, one_and_half, y);
    sync("");
    assert(dashboard.trackpad_sensitivity.value == 150 && (changes == std::vector<int>{150}));
    sync(R"(,"trackpad_sensitivity_percent":150)");
    assert(!dashboard.trackpad_sensitivity.pending);
    const auto click = [&](float x) {
        mouse(vr::VREvent_MouseMove, x, y);
        mouse(vr::VREvent_MouseButtonDown, x, y);
        mouse(vr::VREvent_MouseButtonUp, x, y);
    };
    click(end);
    sync(R"(,"trackpad_sensitivity_percent":200)");
    click(start);
    sync(R"(,"trackpad_sensitivity_percent":50)");
    click(one);
    sync("");
    assert((changes == std::vector<int>{150, 200, 50, 100}));
    assert(!dashboard.trackpad_sensitivity.pending && dashboard.trackpad_sensitivity.value == 100);
    assert(dashboard.pointer_angle.value == ct::DefaultPointerAngle);
}
void hold_duration_sliders() {
    std::vector<std::pair<int, int>> changes;
    Dashboard dashboard(nullptr, [&](ct::ui::Event event) {
        const auto hold = std::get<ct::ui::HoldDurations>(event);
        const auto json = ct::ui::event_json(event);
        assert(ct::json::string(ct::json::field(json.get(), "op")) == "hold_durations");
        assert(ct::json::integer(ct::json::field(json.get(), "short_hold_ms")) ==
               hold.short_hold_ms);
        assert(ct::json::integer(ct::json::field(json.get(), "long_hold_ms")) == hold.long_hold_ms);
        changes.emplace_back(hold.short_hold_ms, hold.long_hold_ms);
    });
    const auto sync = [&](const std::string &holds) {
        assert(accept_text(
            dashboard,
            std::string(
                R"({"op":"status","message":"","pointer_label":"R4","enabled":true,"binding_capture":false,"steam_shortcuts":true,"autostart":true,"pinned":true,"brightness":100,"smoothing_ms":20,"pointer_buttons":128)") +
                holds + "}"));
    };
    const auto mouse = [&](vr::EVREventType type, float x, float y) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.trackedDeviceIndex = 3;
        event.data.mouse = {x, y, vr::VRMouseButton_Left, 0};
        assert(!dashboard.pointer(event));
    };
    const auto drag = [&](const Dashboard::Slider &slider, int value) {
        const float y = float(slider.row + 62 - dashboard.scroll_offset());
        const int minimum = dashboard.slider_min(slider);
        const int maximum = dashboard.slider_max(slider);
        const float x = float(Dashboard::slider_start) +
                        float(Dashboard::slider_end - Dashboard::slider_start) *
                            float(value - minimum) / float(maximum - minimum);
        mouse(vr::VREvent_MouseMove, x, y);
        mouse(vr::VREvent_MouseButtonDown, x, y);
        assert(dashboard.slider_drag && dashboard.slider_drag->slider == &slider);
        mouse(vr::VREvent_MouseButtonUp, x, y);
        assert(!dashboard.slider_drag);
    };
    dashboard.page = 1;
    sync("");
    assert(dashboard.short_hold.value == 1000 && dashboard.long_hold.value == 5000);
    assert(dashboard.hold_timings().short_seconds() == 1 &&
           dashboard.hold_timings().long_seconds() == 5);
    const auto hold_control = dashboard.hit(1000, Dashboard::short_hold_row + 48);
    assert(hold_control && std::string_view(hold_control) == "short_hold");
    dashboard.page = 0;
    assert(dashboard.hit(1000, Dashboard::short_hold_row + 48) != Dashboard::short_hold_slider);
    dashboard.page = 1;
    drag(dashboard.short_hold, 500);
    assert(changes.size() == 1 && changes[0] == std::make_pair(500, 5000));
    assert(dashboard.short_hold.value == 500 &&
           dashboard.pending_holds == std::make_pair(500, 5000));
    sync("");
    assert(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 5000 &&
           dashboard.pending_holds == std::make_pair(500, 5000));
    sync(R"(,"short_hold_ms":500)");
    assert(dashboard.short_hold.value == 500 && !dashboard.pending_holds);
    drag(dashboard.long_hold, 1500);
    assert(changes.size() == 2 && changes[1] == std::make_pair(500, 1500));
    sync(R"(,"short_hold_ms":500,"long_hold_ms":1500)");
    assert(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 1500 &&
           !dashboard.pending_holds);
    dashboard.hovered = nullptr;
    auto image = dashboard.paint();
    assert(cairo_surface_write_to_png(image, "build/hold-durations-check.png") ==
           CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy(image);
    dashboard.page = 0;
    dashboard.hovered = nullptr;
    image = dashboard.paint();
    assert(cairo_surface_write_to_png(image, "build/hold-durations-hints-check.png") ==
           CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy(image);
    dashboard.page = 1;
    drag(dashboard.long_hold, dashboard.slider_min(dashboard.long_hold));
    assert(changes.size() == 3 && changes[2] == std::make_pair(500, 600));
    sync(R"(,"short_hold_ms":500,"long_hold_ms":600)");
    assert(!dashboard.pending_holds && dashboard.long_hold.value == 600);
    sync(R"(,"short_hold_ms":500,"long_hold_ms":1500)");
    assert(dashboard.long_hold.value == 1500);
    drag(dashboard.short_hold, dashboard.slider_max(dashboard.short_hold));
    assert(changes.size() == 4 && changes[3] == std::make_pair(1400, 1500));
    sync(R"(,"short_hold_ms":1400,"long_hold_ms":1500)");
    sync("");
    assert(dashboard.short_hold.value == 1000 && dashboard.long_hold.value == 5000);
    dashboard.hovered = nullptr;
    image = dashboard.paint();
    assert(cairo_surface_write_to_png(image, "build/hold-durations-default-check.png") ==
           CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy(image);

    sync(R"(,"short_hold_ms":500,"long_hold_ms":1500)");
    assert(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 1500);
    drag(dashboard.short_hold, 1000);
    assert(changes.size() == 5 && changes[4] == std::make_pair(1000, 1500));
    assert(dashboard.pending_holds == std::make_pair(1000, 1500));
    drag(dashboard.short_hold, 500);
    assert(changes.size() == 6 && changes[5] == std::make_pair(500, 1500));
    assert(dashboard.pending_holds == std::make_pair(500, 1500));
    sync(R"(,"short_hold_ms":500,"long_hold_ms":1500)");
    assert(!dashboard.pending_holds);
    drag(dashboard.long_hold, 600);
    assert(changes.size() == 7 && changes[6] == std::make_pair(500, 600));
    assert(dashboard.pending_holds == std::make_pair(500, 600));
    sync(R"(,"short_hold_ms":1000,"long_hold_ms":1500)");
    assert(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 600 &&
           dashboard.pending_holds == std::make_pair(500, 600));
    sync(R"(,"short_hold_ms":500,"long_hold_ms":600)");
    assert(!dashboard.pending_holds);

    const float short_y = float(Dashboard::short_hold_row + 62 - dashboard.scroll_offset());
    const int short_minimum = dashboard.slider_min(dashboard.short_hold);
    const int short_maximum = dashboard.slider_max(dashboard.short_hold);
    const float short_x = float(Dashboard::slider_start) +
                          float(Dashboard::slider_end - Dashboard::slider_start) *
                              float(400 - short_minimum) / float(short_maximum - short_minimum);
    mouse(vr::VREvent_MouseMove, short_x, short_y);
    mouse(vr::VREvent_MouseButtonDown, short_x, short_y);
    assert(dashboard.slider_drag && dashboard.slider_drag->slider == &dashboard.short_hold);
    assert(dashboard.short_hold.value == 400);
    sync(R"(,"short_hold_ms":300,"long_hold_ms":2000)");
    assert(dashboard.short_hold.value == 400 && dashboard.long_hold.value == 600);
    mouse(vr::VREvent_MouseButtonUp, short_x, short_y);
    assert(!dashboard.slider_drag);
    assert(changes.size() == 8 && changes[7] == std::make_pair(400, 600));
    assert(dashboard.pending_holds == std::make_pair(400, 600));
    sync(R"(,"short_hold_ms":400,"long_hold_ms":600)");
    assert(!dashboard.pending_holds);
}
void popup_dropdowns() {
    using namespace ct::ui;
    std::vector<PopupSettings> changes;
    Dashboard dashboard(nullptr, [&](Event event) {
        const auto json = event_json(event);
        assert(ct::json::string(ct::json::field(json.get(), "op")) == "popup_settings");
        changes.push_back(PopupSettings::from_json(json.get()));
    });
    const auto click = [&](float x, float y) {
        vr::VREvent_t event{};
        event.eventType = vr::VREvent_MouseMove;
        event.data.mouse.x = x;
        event.data.mouse.y = y;
        assert(!dashboard.pointer(event));
        event.data.mouse.button = vr::VRMouseButton_Left;
        event.eventType = vr::VREvent_MouseButtonDown;
        assert(!dashboard.pointer(event));
        event.eventType = vr::VREvent_MouseButtonUp;
        assert(!dashboard.pointer(event));
    };
    assert(dashboard.popup.size == PopupSize::Minimal &&
           dashboard.popup.position == PopupPosition::Right);
    click(1000, Dashboard::popup_size_y + 24);
    assert(dashboard.open_dropdown == Dashboard::size_dropdown);
    click(1000, dashboard.dropdown_top() + 2 * Dashboard::popup_item_h + 20);
    assert(!dashboard.open_dropdown && dashboard.popup.size == PopupSize::Medium &&
           changes.size() == 1);
    dashboard.scroll_by(Dashboard::row_pitch);
    click(1000, Dashboard::popup_position_y + 24 - dashboard.scroll_offset());
    assert(dashboard.open_dropdown == Dashboard::position_dropdown);
    click(1000,
          dashboard.dropdown_top() + Dashboard::popup_item_h + 20 - dashboard.scroll_offset());
    assert(dashboard.popup.position == PopupPosition::Left && changes.size() == 2 &&
           changes.back().size == PopupSize::Medium);
    click(1000, Dashboard::popup_size_y + 24 - dashboard.scroll_offset());
    click(420, 550);
    assert(!dashboard.open_dropdown && changes.size() == 2);
    dashboard.scroll_by(Dashboard::row_pitch);
    const int offset = dashboard.scroll_offset();
    assert(offset == dashboard.scroll_limit(0));
    click(1000, Dashboard::popup_size_y + 24 - offset);
    assert(dashboard.open_dropdown == Dashboard::size_dropdown);
    assert(dashboard.dropdown_top() - offset >= Dashboard::view_top);
    assert(dashboard.dropdown_top() + 4 * Dashboard::popup_item_h - offset <=
           Dashboard::view_bottom);
    click(1000, dashboard.dropdown_top() + 20 - offset);
    assert(!dashboard.open_dropdown && dashboard.popup.size == PopupSize::Off &&
           dashboard.popup.position == PopupPosition::Left && changes.size() == 3);
    dashboard.page = 1;
    assert(dashboard.hit(1000, Dashboard::popup_size_y + 24) != Dashboard::size_dropdown);
}
void popup_motion() {
    using namespace ct::ui;
    using Card = AlignmentOverlay::Card;
    Dashboard dashboard(nullptr, discard);
    AlignmentOverlay popup(dashboard);
    const auto feedback = [&](double at, const char *state, const char *message, double progress) {
        assert(popup.accept(Feedback{true, state, message, at, progress}));
    };
    const auto preview = [&](const AlignmentOverlay::Frame &frame, double now, const char *path) {
        auto image = popup.paint(frame, now);
        cairo_surface_flush(image);
        assert(cairo_image_surface_get_data(image)[3] == 0);
        assert(cairo_surface_write_to_png(image, path) == CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(image);
    };
    dashboard.popup = {PopupSize::Minimal, PopupPosition::Left};
    feedback(10, "connecting", "Starting Frame cameras.", -1);
    assert(!popup.update(true, 10));
    const auto entering = popup.update(true, 10.08).value();
    assert(entering.opacity > 0 && entering.opacity < 1 && popup.spinning());
    const auto pill = popup.update(true, 10.16).value();
    assert(pill.shape == popup.dimensions(Card::Pill) && pill.x() == 0 &&
           pill.y() == (AlignmentOverlay::height - pill.shape[1]) / 2);
    assert(pill.placement[1] > 0 && pill.placement[1] < .08 && pill.opacity == 1);
    preview(pill, 10.16, "build/popup-minimal-check.png");

    feedback(10.2, "error", "Tracking paused.", -1);
    assert(popup.update(true, 10.2)->shape == pill.shape && !popup.spinning());
    const auto growing = popup.update(true, 10.32).value();
    assert(growing.shape[0] > pill.shape[0] && growing.shape[0] < popup.dimensions(Card::Error)[0]);
    assert(growing.x() == pill.x() && growing.placement == pill.placement);
    feedback(10.4, "error", "Tracking paused.", -1);
    const auto error = popup.update(true, 10.46).value();
    assert(error.shape == popup.dimensions(Card::Error) && error.opacity == 1);
    preview(error, 10.46, "build/popup-error-check.png");

    dashboard.popup.position = PopupPosition::Right;
    assert(popup.update(true, 10.47)->placement == error.placement);
    const auto moving = popup.update(true, 10.59).value();
    assert(moving.x() > 0 && moving.placement[2] > error.placement[2] &&
           moving.shape == error.shape);
    const auto right = popup.update(true, 10.72).value();
    assert(right.x() + right.shape[0] == AlignmentOverlay::width && right.y() == error.y() &&
           right.placement[0] == -error.placement[0] && right.placement[1] == error.placement[1]);
    assert(right.transform().m[2][3] == -AlignmentOverlay::depth);

    dashboard.status_attention = true;
    dashboard.status = "Camera worker stopped. Retrying.";
    dashboard.popup.size = PopupSize::Off;
    assert(!popup.update(true, 10.73) && dashboard.tracking_status() == dashboard.status);
    feedback(10.75, "realign", "Point forward. Hold View + Menu.", .2);
    assert(!popup.update(true, 10.76) && dashboard.tracking_instruction.find("Point forward") == 0);
    dashboard.status_attention = false;
    assert(dashboard.tracking_status() == dashboard.tracking_instruction);

    dashboard.popup = {PopupSize::Minimal, PopupPosition::Center};
    popup.update(true, 10.8);
    assert(popup.update(true, 10.96)->shape == popup.dimensions(Card::Guide));
    feedback(10.97, "restart", "Keep holding View + Menu to restart.", .8);
    assert(popup.update(true, 10.98)->shape == popup.dimensions(Card::Guide) && !popup.spinning());
    feedback(11., "ready", "Gamepad aligned.", 1);
    popup.update(true, 11.);
    assert(popup.update(true, 11.25)->shape == pill.shape);
    popup.hide();
    assert(popup.update(true, 11.26)->opacity == 1);
    const double fading = popup.update(true, 11.35)->opacity;
    assert(fading > 0 && fading < 1 && !popup.update(true, 11.45));
    assert(dashboard.tracking_instruction.empty());

    dashboard.popup.size = PopupSize::Medium;
    feedback(12, "palm", "Hold the gamepad in front of Frame.", -1);
    popup.update(true, 12.);
    const auto medium = popup.update(true, 12.2).value();
    assert(medium.shape == popup.dimensions(Card::Medium) && medium.x() > 0 && medium.y() > 0);
    assert(medium.transform().m[0][3] == 0 && medium.transform().m[1][3] == -.24f);
    dashboard.popup.size = PopupSize::Large;
    popup.update(true, 12.21);
    const auto large = popup.update(true, 12.46).value();
    assert(large.shape == popup.dimensions(Card::Large) && large.x() == 0 && large.y() == 0);
    assert(!popup.update(false, 12.47));
}
void popup_side_bounds() {
    using namespace ct::ui;
    using Overlay = AlignmentOverlay;
    using Card = Overlay::Card;
    struct NarrowSystem : ct_test::System {
        void GetProjectionRaw(vr::EVREye eye, float *left, float *right, float *top,
                              float *bottom) override {
            *left = eye == vr::Eye_Left ? -.35f : -.29f;
            *right = eye == vr::Eye_Left ? .27f : .34f;
            *top = -.15f;
            *bottom = .26f;
        }
    } system;
    const auto narrow = Overlay::visible_bounds(&system);
    assert(narrow.half_width > .14 && narrow.half_width < .20 && narrow.top < .12);
    const auto bounds = [](const Overlay::Frame &frame) {
        const double unit = Overlay::meters * frame.placement[4] / Overlay::width;
        const double left = frame.placement[0] + (frame.x() - Overlay::width / 2.) * unit;
        const double top = frame.placement[1] + (Overlay::height / 2. - frame.y()) * unit;
        return std::array{left, left + frame.shape[0] * unit, top - frame.shape[1] * unit, top};
    };
    constexpr double epsilon = 1e-7;
    for (const auto view : {Overlay::ViewBounds{}, narrow}) {
        for (const auto size : {PopupSize::Minimal, PopupSize::Medium, PopupSize::Large}) {
            for (const auto side : {PopupPosition::Left, PopupPosition::Right}) {
                const auto anchor = Overlay::anchor(side, size, view);
                const auto check = [&](Card card) {
                    const auto edges = bounds({Overlay::dimensions(card), anchor, 1, 1});
                    assert(edges[0] >= -view.half_width - epsilon &&
                           edges[1] <= view.half_width + epsilon &&
                           edges[2] >= view.bottom - epsilon && edges[3] <= view.top + epsilon);
                    const double center = (edges[0] + edges[1]) / 2;
                    assert((side == PopupPosition::Left ? -center : center) >= .03);
                    assert(edges[3] < .13 && anchor[1] > -.1);
                    return side == PopupPosition::Left ? edges[0] : edges[1];
                };
                if (size == PopupSize::Minimal) {
                    const double edge = check(Card::Pill);
                    assert(std::abs(edge - check(Card::Guide)) < epsilon);
                    assert(std::abs(edge - check(Card::Error)) < epsilon);
                    assert(std::abs(edge) <= .29 + epsilon);
                } else {
                    check(size == PopupSize::Medium ? Card::Medium : Card::Large);
                    if (view.half_width == narrow.half_width)
                        assert(anchor[4] < 1);
                }
            }
        }
    }
    assert((Overlay::anchor(PopupPosition::Center, PopupSize::Large, narrow) ==
            Overlay::Placement{0, -.24, .5, .5, 1}));
}
void dashboard_scroll_and_previews() {
    Dashboard dashboard(nullptr, discard);
    dashboard.enabled = dashboard.gamepad_connected = dashboard.debug_available = true;
    dashboard.status = "Tracking with Frame cameras and gamepad motion sensors.";
    dashboard.update = ct::ui::SoftwareUpdate{"Check for a new release.", true, false, false};
    std::ifstream release("release.json");
    const std::string source{std::istreambuf_iterator<char>(release), {}};
    const auto metadata = ct::json::parse(source);
    dashboard.app_version = ct::json::string(ct::json::field(metadata.get(), "version"));

    const auto click = [&](float x, float y) {
        vr::VREvent_t event{};
        event.eventType = vr::VREvent_MouseMove;
        event.data.mouse.x = x;
        event.data.mouse.y = y;
        dashboard.pointer(event);
        event.data.mouse.button = vr::VRMouseButton_Left;
        event.eventType = vr::VREvent_MouseButtonDown;
        dashboard.pointer(event);
        event.eventType = vr::VREvent_MouseButtonUp;
        return dashboard.pointer(event);
    };
    const auto wheel = [&](vr::EVREventType type, float amount) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.data.scroll.ydelta = amount;
        assert(!dashboard.pointer(event));
    };
    const auto pixel = [](cairo_surface_t *image, int x, int y) {
        uint32_t value;
        std::memcpy(&value,
                    cairo_image_surface_get_data(image) +
                        y * cairo_image_surface_get_stride(image) + 4 * x,
                    sizeof(value));
        return value;
    };
    const auto names = std::array{"Tracking", "Controls", "App"};
    const auto directory = std::filesystem::path("build/settings-groups-previews");
    std::filesystem::create_directories(directory);
    for (int tab = 0; tab < int(names.size()); ++tab) {
        dashboard.page = tab;
        assert(dashboard.scroll_offset() == 0 && dashboard.scroll_limit(tab) > 0);
        auto start = dashboard.paint();
        cairo_surface_flush(start);
        assert(pixel(start, Dashboard::content_x + 4, Dashboard::first_row) == 0xff23262e);
        const auto rows =
            tab == 0
                ? std::array{Dashboard::first_row, Dashboard::second_row, Dashboard::smoothing_row}
            : tab == 1
                ? std::array{Dashboard::first_row, Dashboard::angle_row, Dashboard::sensitivity_row}
                : std::array{Dashboard::first_row, Dashboard::second_row, Dashboard::version_row};
        for (const auto row : rows) {
            assert(pixel(start, Dashboard::content_right - 4, row + Dashboard::card_height - 1) ==
                   0xff23262e);
            assert(pixel(start, Dashboard::content_right - 4, row + Dashboard::card_height) ==
                   0xff0e141b);
        }
        if (tab == 0) {
            const int x = Dashboard::inner_x + 4;
            assert(pixel(start, x, Dashboard::recovery_row - 1) == 0xff0e141b);
            assert(pixel(start, x, Dashboard::recovery_button_y - 1) == 0xff23262e);
            assert(pixel(start, x, Dashboard::recovery_button_y) == 0xff3d4450);
            assert(pixel(start, x, Dashboard::recovery_bottom - 1) == 0xff23262e);
            assert(pixel(start, x, Dashboard::recovery_bottom) == 0xff0e141b);
            const int actions_y = Dashboard::recovery_button_y + Dashboard::control_height / 2;
            assert(std::string(click(500, actions_y)) == "recenter");
            assert(std::string(click(1050, actions_y)) == "acquire");
        }
        const int last_row = tab == 0   ? Dashboard::popup_position_y
                             : tab == 1 ? Dashboard::keyboard_row
                                        : Dashboard::debug_log_row;
        const int last_control = last_row + Dashboard::card_height / 2;
        const auto offscreen = dashboard.hit(1050, last_control);
        assert(!offscreen || std::string_view(offscreen) == "quit");
        assert(cairo_surface_write_to_png(
                   start, (directory / (std::string(names[tab]) + " - Main.png")).c_str()) ==
               CAIRO_STATUS_SUCCESS);

        wheel(tab == 1 ? vr::VREvent_ScrollSmooth : vr::VREvent_ScrollDiscrete,
              tab == 1 ? -.1f : -1.f);
        assert(dashboard.scroll_offset() > 0 &&
               dashboard.scroll_offset() < dashboard.scroll_limit(tab));
        for (int y = dashboard.scroll_offset(); y < dashboard.scroll_limit(tab);
             y += Dashboard::row_pitch)
            assert(!click(Dashboard::content_right + 12, Dashboard::view_bottom - 18));
        const int offset = dashboard.scroll_offset();
        assert(offset == dashboard.scroll_limit(tab));
        const int visible_control = last_control - offset;
        if (tab == 0)
            assert(dashboard.hit(1050, visible_control) == Dashboard::position_dropdown);
        if (tab == 1) {
            const int toggle_y = Dashboard::shortcuts_row + Dashboard::card_height / 2 - offset;
            assert(std::string(click(1100, toggle_y)) == "steam_shortcuts");
            assert(!click(1100, visible_control));
        }
        if (tab == 2)
            assert(std::string(click(1050, visible_control)) == "save_debug_log");
        dashboard.hovered = nullptr;
        auto end = dashboard.paint();
        cairo_surface_flush(end);
        assert(pixel(end, Dashboard::content_x + 4,
                     Dashboard::view_bottom - Dashboard::card_gap - 1) == 0xff23262e);
        assert(pixel(end, Dashboard::content_x + 4, Dashboard::view_bottom) == 0xff0e141b);
        const size_t stride = cairo_image_surface_get_stride(start);
        const auto original = cairo_image_surface_get_data(start);
        const auto scrolled = cairo_image_surface_get_data(end);
        assert(std::memcmp(original, scrolled, stride * Dashboard::view_top) == 0);
        assert(std::memcmp(original + stride * Dashboard::view_bottom,
                           scrolled + stride * Dashboard::view_bottom,
                           stride * (Dashboard::height - Dashboard::view_bottom)) == 0);
        assert(cairo_surface_write_to_png(
                   end, (directory / (std::string(names[tab]) + " - Scrolled.png")).c_str()) ==
               CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(start);
        cairo_surface_destroy(end);
        for (int y = offset; y > 0; y -= Dashboard::row_pitch)
            assert(!click(Dashboard::content_right + 12, Dashboard::view_top + 18));
        assert(dashboard.scroll_offset() == 0);
    }
    assert(dashboard.page == 2 && dashboard.scroll_limit(2) > 0);
    const int online_limit = dashboard.scroll_limit(2);
    dashboard.update.reset();
    assert(dashboard.scroll_limit(2) == online_limit - Dashboard::row_pitch);
    dashboard.scroll_by(dashboard.scroll_limit(2));
    assert(std::string(click(1050, Dashboard::debug_log_row + Dashboard::card_height / 2 -
                                       Dashboard::row_pitch - dashboard.scroll_offset())) ==
           "save_debug_log");
}
void dashboard_overlay_events() {
    QueuedOverlay overlay;
    std::vector<std::string> actions;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        actions.push_back(std::get<ct::ui::Action>(event).name);
    });
    const auto click = [&](float x, float y) {
        vr::VREvent_t event{};
        event.data.mouse.x = x;
        event.data.mouse.y = y;
        event.data.mouse.button = vr::VRMouseButton_Left;
        for (const auto type :
             {vr::VREvent_MouseMove, vr::VREvent_MouseButtonDown, vr::VREvent_MouseButtonUp}) {
            event.eventType = type;
            overlay.queue.push_back(event);
        }
        dashboard.events();
    };
    click(100, 245);
    assert(dashboard.page == 1);
    dashboard.scroll_by(dashboard.scroll_limit(1));
    const int first_navigation_control =
        Dashboard::shortcuts_row + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1100, first_navigation_control);
    assert((actions == std::vector<std::string>{"steam_shortcuts"}));
    actions.clear();
    click(100, 170);
    assert(dashboard.page == 0);
    click(1100, Dashboard::second_row + Dashboard::card_height / 2);
    assert((actions == std::vector<std::string>{"toggle"}));
    click(1120, Dashboard::smoothing_row + Dashboard::card_height / 2);
    assert(actions.back() == "smoothing_up");
    const int button =
        Dashboard::recovery_button_y + Dashboard::control_height / 2 - dashboard.scroll_offset();
    const int hint = Dashboard::recovery_hint_y + Dashboard::recovery_hint_height / 2 -
                     dashboard.scroll_offset();
    click(500, button);
    assert(actions.size() == 2);
    dashboard.enabled = dashboard.gamepad_connected = true;
    click(500, hint);
    assert(actions.size() == 2);
    click(500, button);
    click(1000, button);
    assert((actions == std::vector<std::string>{"toggle", "smoothing_up", "recenter", "acquire"}));
}
void bindings_overlay_events() {
    QueuedOverlay overlay;
    std::vector<ct::ui::BindingEdit> edits;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        edits.push_back(std::get<ct::ui::BindingEdit>(event));
    });
    dashboard.gamepad_connected = true;
    std::ifstream release("release.json");
    const std::string source{std::istreambuf_iterator<char>(release), {}};
    const auto metadata = ct::json::parse(source);
    dashboard.app_version = ct::json::string(ct::json::field(metadata.get(), "version"));
    const auto click = [&](float x, float y) {
        vr::VREvent_t event{};
        event.data.mouse.x = x;
        event.data.mouse.y = y;
        event.data.mouse.button = vr::VRMouseButton_Left;
        for (const auto type :
             {vr::VREvent_MouseMove, vr::VREvent_MouseButtonDown, vr::VREvent_MouseButtonUp}) {
            event.eventType = type;
            overlay.queue.push_back(event);
        }
        dashboard.events();
    };
    const auto render = [&](const char *name) {
        auto image = dashboard.paint();
        auto path = std::filesystem::path("build/settings-groups-previews") / name;
        assert(cairo_surface_write_to_png(image, path.c_str()) == CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(image);
    };
    click(100, 316);
    assert(dashboard.page == Dashboard::bindings_tab);
    assert(!dashboard.hit(1050, Dashboard::view_bottom + 5));
    render("Bindings - Tracking.png");
    for (const auto group : {3, 7}) {
        const int offset = Dashboard::bindings_row(group) - Dashboard::section_heading_height -
                           Dashboard::view_top;
        dashboard.scroll_by(offset - dashboard.scroll_offset());
        dashboard.hovered = nullptr;
        render(group == 3 ? "Bindings - Navigation.png" : "Bindings - Steam Shortcuts.png");
    }
    const auto reset_row = Dashboard::bindings_row(ct::BindingCount);
    dashboard.scroll_by(dashboard.scroll_limit(dashboard.page));
    dashboard.hovered = nullptr;
    render("Bindings - Reset.png");
    const auto recenter = Dashboard::bindings_row(ct::binding_index(ct::BindingAction::Recenter)) +
                          Dashboard::card_height / 2 - dashboard.scroll_offset();
    assert(dashboard.hit(1050, recenter) ==
           ct::BindingDefinitions[ct::binding_index(ct::BindingAction::Recenter)].key);
    const int reset_y = reset_row + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1050, reset_y);
    assert(edits.empty() && dashboard.confirm_binding_reset);
    click(1050, reset_y);
    assert(edits.size() == 1 && edits.back().kind == "reset_all");
    const size_t screenshot = ct::binding_index(ct::BindingAction::Screenshot);
    const int edit_y = Dashboard::bindings_row(screenshot) + Dashboard::card_height / 2 -
                       dashboard.scroll_offset();
    click(1050, edit_y);
    assert(dashboard.editing_binding == ct::BindingAction::Screenshot);
    assert(dashboard.scroll_offset() == 0);
    const int list_scroll = dashboard.bindings_scroll;
    assert(dashboard.hit(Dashboard::back_binding_x + 12, Dashboard::back_binding_y + 20) ==
           Dashboard::close_binding);
    assert(!dashboard.hit(Dashboard::back_binding_x - 1, Dashboard::back_binding_y + 20));
    const auto apply_settings = [&](const ct::Bindings &bindings) {
        auto status = ct::json::parse(R"({"op":"status","message":"Tracking","pointer_label":"R4",
            "enabled":true,"binding_capture":false,"steam_shortcuts":true,"autostart":true,
            "pinned":true,"brightness":100,"smoothing_ms":20,"pointer_buttons":128})");
        bindings.write(status.get());
        const auto command = ct::ui::command(status.get());
        assert(command && dashboard.accept(*command));
    };
    const auto select_mode = [&](size_t slot, ct::BindingMode mode) {
        const auto id = Dashboard::activation_dropdowns[slot];
        const int center =
            dashboard.dropdown_y(id) + Dashboard::card_height / 2 - dashboard.scroll_offset();
        click(1050, center);
        assert(dashboard.open_dropdown == id);
        const int option = dashboard.dropdown_top() - dashboard.scroll_offset() +
                           (int(mode) - 1) * Dashboard::popup_item_h + Dashboard::popup_item_h / 2;
        click(1050, option);
        assert(edits.back().kind == "activation" && edits.back().mode == mode &&
               edits.back().slot == slot);
        assert(!dashboard.open_dropdown);
    };
    select_mode(0, ct::BindingMode::Hold);
    auto values = dashboard.bindings;
    assert(values.set_mode(ct::BindingAction::Screenshot, 0, *edits.back().mode));
    values[ct::BindingAction::Screenshot][1] = 0x80 | 0x100;
    apply_settings(values);
    select_mode(1, ct::BindingMode::DoubleTap);
    assert(values.set_mode(ct::BindingAction::Screenshot, 1, *edits.back().mode));
    apply_settings(values);
    dashboard.hovered = nullptr;
    render("Bindings - Activation editor.png");
    {
        auto image = dashboard.paint();
        auto c = cairo_create(image);
        cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        const auto text = ButtonGlyphs::instance().layout(c, "Back to Bindings", 24);
        assert(text.width < Dashboard::back_binding_w - 2 * Dashboard::padding);
        cairo_destroy(c);
        cairo_surface_destroy(image);
    }
    const auto primary = Dashboard::activation_dropdowns[0];
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    assert(dashboard.open_dropdown == primary);
    dashboard.hovered = nullptr;
    render("Bindings - Activation picker.png");
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    assert(!dashboard.open_dropdown);
    const int slot_y = dashboard.binding_edit_row(1) + Dashboard::card_height / 2;
    click(1050, slot_y);
    assert(edits.back().kind == "capture" && edits.back().slot == 1);
    vr::VREvent_t leave{};
    leave.eventType = vr::VREvent_OverlayHidden;
    overlay.queue.push_back(leave);
    dashboard.events();
    assert(edits.back().kind == "cancel" && !dashboard.capture_pending);
    click(830, dashboard.binding_edit_row(0) + Dashboard::card_height / 2);
    assert(edits.back().kind == "clear" && edits.back().slot == 0);
    dashboard.scroll_by(dashboard.scroll_limit(dashboard.page));
    const int last_y =
        dashboard.bindings_last_row() + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1050, last_y);
    assert(edits.back().kind == "reset");
    assert(dashboard.hit(Dashboard::back_binding_x + 12, Dashboard::back_binding_y + 20) ==
           Dashboard::close_binding);
    const int alternate_y =
        dashboard.binding_edit_row(2) + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1050, alternate_y);
    assert(edits.back().kind == "capture" && edits.back().slot == 2);
    click(Dashboard::back_binding_x + 120, Dashboard::back_binding_y + 26);
    assert(!dashboard.editing_binding && !dashboard.capture_pending &&
           edits.back().kind == "cancel");
    assert(dashboard.scroll_offset() == list_scroll);

    values[ct::BindingAction::Realign] = {0x4040, 0x80 | 0x20000, 0};
    values[ct::BindingAction::Restart] = {0x40000, 0, 0};
    assert(values.set_mode(ct::BindingAction::Realign, 1, ct::BindingMode::DoubleTap));
    assert(values.set_mode(ct::BindingAction::Restart, 0, ct::BindingMode::Press));
    apply_settings(values);
    click(100, 169);
    assert(dashboard.page == 0);
    const auto realign = dashboard.binding_text(ct::BindingAction::Realign, true);
    assert(realign.find("then release") != std::string::npos &&
           realign.find("tap twice") != std::string::npos);
    assert(dashboard.binding_text(ct::BindingAction::Restart, true).find("(press)") !=
           std::string::npos);
    assert(dashboard.recovery_extra_height() == Dashboard::recovery_hint_pitch);
    const int extra = dashboard.recovery_extra_height();
    assert(dashboard.hit(1120, Dashboard::smoothing_row + extra + Dashboard::card_height / 2) ==
           std::string_view("smoothing_up"));
    render("Tracking - Live activation hints.png");
    dashboard.scroll_by(dashboard.scroll_limit(0));
    const auto position_y = dashboard.dropdown_y(Dashboard::position_dropdown) +
                            Dashboard::card_height / 2 - dashboard.scroll_offset();
    assert(dashboard.hit(1050, position_y) == Dashboard::position_dropdown);
}
struct PointerSystem : ct_test::System {
    bool connected = true;
    vr::ETrackedDeviceClass device_class = vr::TrackedDeviceClass_Controller;
    std::string type = "frame_controller";
    vr::ETrackedPropertyError error = vr::TrackedProp_Success;
    bool IsTrackedDeviceConnected(uint32_t device) override {
        return connected && device >= 1 && device <= 3;
    }
    vr::ETrackedDeviceClass GetTrackedDeviceClass(uint32_t) override {
        return device_class;
    }
    uint32_t GetStringTrackedDeviceProperty(uint32_t device, vr::ETrackedDeviceProperty property,
                                            char *value, uint32_t size,
                                            vr::ETrackedPropertyError *result) override {
        const auto name = device == 2 ? "controllerutils_sc26" : type;
        assert(property == vr::Prop_ControllerType_String && size > name.size());
        *result = error;
        std::memcpy(value, name.c_str(), name.size() + 1);
        return uint32_t(name.size() + 1);
    }
};
struct GripInput {
    using Input = ct::steamvr::ControllerInput;
    inline static uint64_t down = 0;
    inline static int result = 0, error = 0;
    inline static uint32_t tag = 33, size = 72, type = 1, visibility = 3;
    inline static uint8_t invalid_boolean = 0;
    inline static unsigned reads = 0;
    static uint64_t container(uint32_t device) {
        assert(device == 1 || device == 3);
        return device + 100;
    }
    static int read(uint64_t root, Input::PathRead *batch, uint32_t count) {
        assert(count == 1 && root >= 101 && root <= 103);
        assert(batch->size == sizeof(Input::InputValue) &&
               std::string(batch->name) == "/input/grip/click");
        ++reads;
        Input::InputValue value{};
        value.type = type;
        value.visibility = visibility;
        value.value[0] = invalid_boolean ? invalid_boolean : bool(down & (1ull << (root - 100)));
        std::memcpy(batch->buffer, &value, sizeof(value));
        batch->required = size;
        batch->tag = tag;
        batch->error = error;
        return result;
    }
};
void pointer_handoff() {
    PointerSystem system;
    Vr runtime;
    runtime.system = &system;
    runtime.controller_input = {GripInput::read, GripInput::container};
    std::vector<bool> events;
    Dashboard dashboard(nullptr, [&](const ct::ui::Event &event) {
        if (const auto change = std::get_if<ct::ui::PointerEnabled>(&event))
            events.push_back(change->enabled);
    });
    ControllerPointer pointer(runtime, dashboard);
    pointer.input_time = 100;
    const auto poll = [&] { pointer.grips(runtime.controller_input.grips(system)); };
    for (uint32_t device : {1u, 3u}) {
        pointer.set_enabled(true);
        events.clear();
        poll();
        assert(GripInput::reads && pointer.grip_known == ((1ull << 1) | (1ull << 3)));
        GripInput::down = 1ull << device;
        poll();
        poll();
        assert(!pointer.enabled && !dashboard.input_enabled && events == std::vector<bool>{false});
        assert(pointer.accept(ct::ui::Operation::InputToggle));
        assert(pointer.enabled);
        assert(events == (std::vector<bool>{false, true}));
        poll();
        poll();
        assert(pointer.enabled);
        GripInput::down = 0;
        poll();
        assert(pointer.enabled);
    }
    const auto rejected = [&] {
        GripInput::down = 1ull << 1;
        poll();
        assert(pointer.enabled && pointer.grip_known == 0);
        GripInput::down = 0;
    };
    for (auto field :
         {&GripInput::tag, &GripInput::size, &GripInput::type, &GripInput::visibility}) {
        const auto saved = *field;
        *field = saved + 1;
        rejected();
        *field = saved;
    }
    GripInput::invalid_boolean = 2;
    rejected();
    GripInput::invalid_boolean = 0;
    GripInput::result = 1;
    rejected();
    GripInput::result = 0;
    GripInput::error = 1;
    rejected();
    GripInput::error = 0;
    system.type = "";
    rejected();
    system.type = "frame_controller";
    system.error = vr::TrackedProp_UnknownProperty;
    rejected();
    system.error = vr::TrackedProp_Success;
    system.device_class = vr::TrackedDeviceClass_HMD;
    rejected();
    system.device_class = vr::TrackedDeviceClass_Controller;
    system.connected = false;
    rejected();
    system.connected = true;
    GripInput::down = 1ull << 1;
    poll();
    assert(pointer.enabled);
    GripInput::down = 0;
    poll();
    GripInput::down = 1ull << 1;
    poll();
    assert(!pointer.enabled);
}

} // namespace
int main() {
    struct FontCleanup {
        ~FontCleanup() {
            ButtonGlyphs::instance().cache.clear();
            cairo_debug_reset_static_data();
            FcFini();
        }
    } fonts;
    try {
        pointer_handoff();
        pointer_angle_slider();
        trackpad_sensitivity_slider();
        hold_duration_sliders();
        popup_dropdowns();
        popup_motion();
        popup_side_bounds();
        dashboard_scroll_and_previews();
        dashboard_overlay_events();
        bindings_overlay_events();
        Dashboard dashboard(nullptr, discard);
        const int toggle_y = Dashboard::second_row + Dashboard::card_height / 2;
        if (!dashboard.hit(320, toggle_y) ||
            std::string(dashboard.hit(320, toggle_y)) != "toggle" || dashboard.hit(20, 20) ||
            dashboard.hit(270, toggle_y))
            throw std::runtime_error("dashboard hit test failed");
        vr::VREvent_t event{};
        event.eventType = vr::VREvent_MouseMove;
        event.data.mouse.x = 320;
        event.data.mouse.y = toggle_y;
        dashboard.pointer(event);
        event.eventType = vr::VREvent_MouseButtonDown;
        event.data.mouse = {};
        event.data.mouse.button = vr::VRMouseButton_Left;
        dashboard.pointer(event);
        event.eventType = vr::VREvent_MouseButtonUp;
        const auto action = dashboard.pointer(event);
        if (!action || std::string(action) != "toggle" || dashboard.pointer(event))
            throw std::runtime_error("dashboard pointer click failed");
        event.eventType = vr::VREvent_MouseButtonDown;
        dashboard.pointer(event);
        event.eventType = vr::VREvent_FocusLeave;
        dashboard.pointer(event);
        event.eventType = vr::VREvent_MouseButtonUp;
        if (dashboard.pointer(event) || dashboard.hovered)
            throw std::runtime_error("dashboard pointer leave failed");
        accept_text(dashboard, R"({"op":"app_info","version":"0.1.0"})");
        const auto check_layout = [&](cairo_surface_t *surface) {
            cairo_surface_flush(surface);
            const auto data = cairo_image_surface_get_data(surface);
            const auto stride = cairo_image_surface_get_stride(surface);
            const auto check_text = [&](int x, int y, int w, int h) {
                uint32_t background = 0;
                std::memcpy(&background, data + y * stride + x * 4, 4);
                int top = y + h, bottom = y - 1;
                for (int yy = y; yy < y + h; ++yy)
                    for (int xx = x; xx < x + w; ++xx) {
                        uint32_t pixel = 0;
                        std::memcpy(&pixel, data + yy * stride + xx * 4, 4);
                        if ((pixel & 0xffffffu) != (background & 0xffffffu)) {
                            top = std::min(top, yy);
                            bottom = std::max(bottom, yy);
                        }
                    }
                if (bottom < top || std::abs((top + bottom + 1) / 2. - (y + h / 2.)) > 1)
                    throw std::runtime_error("settings text is not vertically centered at " +
                                             std::to_string(x) + "," + std::to_string(y));
            };
            for (const auto &b : dashboard.buttons) {
                if ((b.page != -1 && b.page != dashboard.page) || !dashboard.button_visible(b))
                    continue;
                const int y =
                    dashboard.button_y(b) - (b.page == -1 ? 0 : dashboard.scroll_offset());
                if (b.page != -1 && (y < Dashboard::view_top || y + b.h > Dashboard::view_bottom))
                    continue;
                const int inset = b.kind == Dashboard::Switch || b.kind == Dashboard::Navigation
                                      ? Dashboard::padding
                                      : Dashboard::card_gap;
                const int text_width = b.w - (b.kind == Dashboard::Switch ? 144 : 2 * inset);
                check_text(b.x + inset, y, text_width, b.h);
            }
        };
        {
            Vr unused;
            ControllerPointer pointer(unused, dashboard);
            accept_text(pointer, R"({"op":"keyboard_typing","active":true})");
            if (!pointer.keyboard_typing)
                throw std::runtime_error("keyboard mode was discarded");
            bool bad_keyboard = false;
            try {
                accept_text(pointer, R"({"op":"keyboard_typing","active":1})");
            } catch (const std::exception &) {
                bad_keyboard = true;
            }
            if (!bad_keyboard || !pointer.keyboard_typing)
                throw std::runtime_error("invalid keyboard mode changed state");
            for (bool enabled : {false, true}) {
                pointer.enabled = enabled;
                dashboard.hovered = dashboard.pressed = "toggle";
                dashboard.dirty = false;
                accept_text(pointer, R"({"op":"input_off"})");
                if (pointer.enabled || dashboard.hovered || dashboard.pressed || !dashboard.dirty)
                    throw std::runtime_error(
                        "tracking failure left dashboard selection or press active");
            }
            const auto input = [&](double time, uint32_t buttons) {
                return accept_text(
                    pointer, "{\"op\":\"controls\",\"time\":" + std::to_string(time) +
                                 ",\"buttons\":" + std::to_string(buttons) +
                                 ",\"triggers\":[0,0],\"left_pad\":[0,0,0],\"right_pad\":[0,0,"
                                 "0],\"left_stick\":[0,0],\"right_stick\":[0,0]}");
            };
            assert(input(100, 0));
            assert(!pointer.enabled);
            assert(pointer.accept(ct::ui::Operation::InputToggle) && pointer.enabled);
            assert(input(100.01, 0x80) && pointer.enabled);
            assert(pointer.accept(ct::ui::Operation::InputToggle) && !pointer.enabled);
            bool rejected = false;
            try {
                accept_text(pointer, "{\"op\":\"controls\",\"time\":101,\"buttons\":1e100}");
            } catch (const std::exception &) {
                rejected = true;
            }
            if (!rejected)
                throw std::runtime_error("invalid pointer input accepted");
        }
        auto image = dashboard.paint();
        check_layout(image);
        const auto rc = cairo_surface_write_to_png(image, "build/dashboard-check.png");
        cairo_surface_destroy(image);
        if (rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("dashboard image failed");
        dashboard.enabled = true;
        const int action_y = Dashboard::recovery_button_y + 24 - dashboard.scroll_offset();
        if (dashboard.hit(320, action_y) || dashboard.hit(900, action_y))
            throw std::runtime_error("tracking actions enabled without gamepad");
        dashboard.gamepad_connected = true;
        if (!dashboard.hit(320, action_y) || !dashboard.hit(900, action_y) ||
            std::string(dashboard.hit(900, action_y)) != "acquire")
            throw std::runtime_error("connected tracking actions unavailable");
        const int hint_y = Dashboard::recovery_hint_y + 10 - dashboard.scroll_offset();
        if (dashboard.hit(320, hint_y) || dashboard.hit(900, hint_y))
            throw std::runtime_error("shortcut note became a button");
        dashboard.status = "Tracking starts automatically when your gamepad connects.";
        image = dashboard.paint();
        check_layout(image);
        const auto enabled_rc =
            cairo_surface_write_to_png(image, "build/dashboard-tracking-enabled-check.png");
        cairo_surface_destroy(image);
        if (enabled_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("enabled tracking image failed");
        dashboard.page = 1;
        dashboard.input_enabled = true;
        dashboard.input_state = "Laser - swipe right pad for cursor";
        image = dashboard.paint();
        check_layout(image);
        const auto controls_rc =
            cairo_surface_write_to_png(image, "build/dashboard-controls-check.png");
        cairo_surface_destroy(image);
        if (controls_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("controls image failed");
        dashboard.page = 2;
        dashboard.update = ct::ui::SoftwareUpdate{"Check for a new release.", true, false, false};
        dashboard.scroll_by(dashboard.scroll_limit(2));
        const int debug_y = Dashboard::debug_logging_row + 48 - dashboard.scroll_offset();
        const int save_y = Dashboard::debug_log_row + 48 - dashboard.scroll_offset();
        const int automatic_y = Dashboard::automatic_updates_row + 48 - dashboard.scroll_offset();
        const int version_y = Dashboard::version_row + 48 - dashboard.scroll_offset();
        assert(std::string(dashboard.hit(320, debug_y)) == "debug_logging");
        assert(!dashboard.hit(1050, save_y));
        accept_text(
            dashboard,
            R"({"op":"app_info","version":"0.1.0","debug":{"recording":true,"available":true,"busy":true,"message":"Saving to Downloads..."}})");
        assert(dashboard.debug_recording && !dashboard.hit(320, debug_y) &&
               !dashboard.hit(1050, save_y));
        accept_text(
            dashboard,
            R"({"op":"app_info","version":"0.1.0","debug":{"recording":false,"available":true,"busy":false,"message":"Saved in Downloads."}})");
        assert(!dashboard.debug_recording &&
               std::string(dashboard.hit(1050, save_y)) == "save_debug_log");
        assert(std::string(dashboard.hit(320, automatic_y)) == "automatic_updates");
        assert(std::string(dashboard.hit(1000, version_y)) == "check_updates");
        dashboard.update->ready = true;
        assert(std::string(dashboard.hit(1000, version_y)) == "apply_update");
        dashboard.update->busy = true;
        assert(!dashboard.hit(1000, version_y));
        dashboard.update->ready = dashboard.update->busy = false;
        image = dashboard.paint();
        check_layout(image);
        cairo_surface_flush(image);
        const auto app_pixels = cairo_image_surface_get_data(image);
        const auto app_stride = cairo_image_surface_get_stride(image);
        for (int y = 0; y < Dashboard::height; ++y)
            for (int x = 0; x < Dashboard::width; ++x) {
                uint32_t pixel = 0;
                std::memcpy(&pixel, app_pixels + y * app_stride + x * 4, 4);
                if ((pixel & 0xffffffu) == 0x1a9fffu && !dashboard.hit(float(x), float(y)))
                    throw std::runtime_error("settings accent escaped its control");
            }
        const auto app_rc = cairo_surface_write_to_png(image, "build/dashboard-app-check.png");
        cairo_surface_destroy(image);
        if (app_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("app settings image failed");
        accept_text(dashboard, R"({"op":"app_info","version":"0.1.0"})");
        image = dashboard.paint();
        const auto offline_rc =
            cairo_surface_write_to_png(image, "build/dashboard-app-preview.png");
        cairo_surface_destroy(image);
        if (offline_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("offline settings image failed");
        dashboard.hovered = dashboard.hit(1080, 180);
        image = dashboard.paint();
        check_layout(image);
        cairo_surface_destroy(image);
        dashboard.hovered = nullptr;
        AlignmentOverlay alignment(dashboard);
        const auto paint_alignment = [&](double now) {
            alignment.update(true, now);
            return alignment.paint(alignment.update(true, now + .26).value(), now + .26);
        };
        accept_text(
            alignment,
            R"({"op":"tracking_feedback","active":true,"time":10,"state":"palm","message":"Hold the gamepad in front of Frame, buttons up, with its top edge roughly away from you.","progress":null})");
        if (!alignment.visible(10.1) || alignment.visible(10.6) || alignment.visible(9.9))
            throw std::runtime_error("alignment freshness failed");
        image = paint_alignment(10.01);
        const auto alignment_rc = cairo_surface_write_to_png(image, "build/alignment-check.png");
        cairo_surface_destroy(image);
        accept_text(alignment, R"({"op":"tracking_feedback","active":false})");
        if (alignment.visible(10.1) || alignment_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("alignment check failed");
        for (
            const auto *command :
            {R"({"op":"tracking_feedback","active":true,"time":10,"state":"unknown","message":"test","progress":null})",
             R"({"op":"tracking_feedback","active":true,"time":10,"state":"palm","message":"test","progress":1.1})",
             R"({"op":"tracking_feedback","active":true,"time":10,"state":"palm","message":"test"})"}) {
            bool rejected = false;
            try {
                accept_text(alignment, command);
            } catch (const std::exception &) {
                rejected = true;
            }
            if (!rejected)
                throw std::runtime_error("invalid gamepad feedback was accepted");
        }
        accept_text(
            alignment,
            R"({"op":"tracking_feedback","active":true,"time":11,"state":"realign","message":"Look ahead and point the gamepad the same way. Hold the gamepad still for a moment.","progress":null})");
        image = paint_alignment(11.01);
        const auto heading_rc =
            cairo_surface_write_to_png(image, "build/alignment-heading-check.png");
        cairo_surface_destroy(image);
        if (heading_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("heading feedback image failed");
        accept_text(
            alignment,
            R"({"op":"tracking_feedback","active":true,"time":12,"state":"restart","message":"Release View + Menu for heading correction, or keep holding to 5 seconds to restart tracking.","progress":0.5})");
        image = paint_alignment(12.01);
        const auto restart_rc =
            cairo_surface_write_to_png(image, "build/alignment-restart-check.png");
        cairo_surface_destroy(image);
        if (restart_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("restart feedback image failed");
        accept_text(
            alignment,
            R"({"op":"tracking_feedback","active":true,"time":13,"state":"ready","message":"Gamepad aligned. Point where you look and hold View + Menu for one second to set heading.","progress":1})");
        image = paint_alignment(13.01);
        const auto ready_rc = cairo_surface_write_to_png(image, "build/alignment-ready-check.png");
        cairo_surface_destroy(image);
        if (ready_rc != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("ready feedback image failed");
        std::cout << "{\"dashboard_check\":true}" << std::endl;
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
