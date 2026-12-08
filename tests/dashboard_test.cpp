#include "test_harness.h"
#include "ui/alignment.h"
#include "ui/dashboard.h"
#include "ui/pointer.h"
#include "../driver/tip_cursor.h"
#include "fake_openvr.h"
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>

using namespace ct::ui;
namespace {
void save_preview(cairo_surface_t *surface, const char *path) {
    CHECK_EQ(cairo_surface_status(surface), CAIRO_STATUS_SUCCESS);
    const auto enabled = std::getenv("CT_WRITE_PREVIEWS");
    if (enabled && std::string_view(enabled) == "1") {
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        CHECK_EQ(cairo_surface_write_to_png(surface, path), CAIRO_STATUS_SUCCESS);
    }
}
void finish_preview(cairo_surface_t *surface, const char *path) {
    const std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> image(
        surface, cairo_surface_destroy);
    save_preview(image.get(), path);
}
template <class Paint> cairo_surface_t *paint_image(int width, int height, Paint paint) {
    auto image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    auto c = cairo_create(image);
    cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    paint(c);
    cairo_destroy(c);
    cairo_surface_flush(image);
    return image;
}
cairo_surface_t *paint(const Dashboard &dashboard) {
    return paint_image(Dashboard::width, Dashboard::height,
                       [&](cairo_t *c) { dashboard.paint(c); });
}
cairo_surface_t *paint(const AlignmentOverlay &popup, const AlignmentOverlay::Frame &frame,
                       double now) {
    return paint_image(AlignmentOverlay::width, AlignmentOverlay::height,
                       [&](cairo_t *c) { popup.paint(c, frame, now); });
}
Status enabled_status() {
    Status status{};
    status.enabled = status.steam_shortcuts = status.autostart = status.pinned = true;
    status.smoothing = 20;
    status.pointer_angle_deg = ct::DefaultPointerAngle;
    status.trackpad_sensitivity_percent = ct::DefaultTrackpadSensitivity;
    return status;
}
void apply(Dashboard &dashboard, Status status) {
    assert(dashboard.accept(std::make_unique<Status>(std::move(status))));
}
void release_version(Dashboard &dashboard) {
    std::ifstream release("release.json");
    const std::string source{std::istreambuf_iterator<char>(release), {}};
    const auto metadata = ct::json::parse(source);
    dashboard.app_version = ct::json::string(ct::json::field(metadata.get(), "version"));
}
uint32_t pixel(cairo_surface_t *image, int x, int y) {
    uint32_t value;
    std::memcpy(&value,
                cairo_image_surface_get_data(image) + y * cairo_image_surface_get_stride(image) +
                    4 * x,
                sizeof(value));
    return value;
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
vr::VREvent_t mouse_event(vr::EVREventType type, float x, float y, unsigned device = 0,
                          unsigned cursor = 0) {
    vr::VREvent_t event{};
    event.eventType = type;
    event.trackedDeviceIndex = device;
    event.data.mouse = {x, y, vr::VRMouseButton_Left, cursor};
    return event;
}
void queue_click(Dashboard &dashboard, QueuedOverlay &overlay, float x, float y) {
    for (const auto type :
         {vr::VREvent_MouseMove, vr::VREvent_MouseButtonDown, vr::VREvent_MouseButtonUp})
        overlay.queue.push_back(mouse_event(type, x, y));
    dashboard.events();
}
Control click_at(Dashboard &dashboard, float x, float y) {
    assert(dashboard.pointer(mouse_event(vr::VREvent_MouseMove, x, y)) == Control::None);
    assert(dashboard.pointer(mouse_event(vr::VREvent_MouseButtonDown, x, y)) == Control::None);
    return dashboard.pointer(mouse_event(vr::VREvent_MouseButtonUp, x, y));
}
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
    dashboard.page = Tab::Controls;
    const auto sync_angle = [&](int angle) {
        auto status = enabled_status();
        status.pointer_angle_deg = angle;
        apply(dashboard, std::move(status));
    };
    const auto mouse = [&](vr::EVREventType type, Dashboard::MouseSource source,
                           std::array<float, 2> point) {
        overlay.queue.push_back(mouse_event(type, point[0], point[1], source.first, source.second));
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
        for (int repeat = 0; repeat < 2; ++repeat) {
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
    dashboard.render(false, false);
    assert(!dashboard.slider_drag && applied == ct::MaxPointerAngle);
    const std::array app_tab{100.f, 387.f};
    mouse(vr::VREvent_MouseMove, sources[1], app_tab);
    mouse(vr::VREvent_MouseButtonDown, sources[1], app_tab);
    mouse(vr::VREvent_MouseButtonUp, sources[1], app_tab);
    assert(dashboard.page == Tab::App && !dashboard.slider_drag);
}
void trackpad_sensitivity_slider() {
    QueuedOverlay overlay;
    std::vector<int> changes;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        changes.push_back(std::get<TrackpadSensitivity>(event).percent);
    });
    assert(dashboard.trackpad_sensitivity.value == 100);
    const auto mouse = [&](vr::EVREventType type, float x, float y, unsigned device = 3) {
        overlay.queue.push_back(mouse_event(type, x, y, device));
        dashboard.events();
    };
    mouse(vr::VREvent_MouseMove, 100, 245);
    mouse(vr::VREvent_MouseButtonDown, 100, 245);
    mouse(vr::VREvent_MouseButtonUp, 100, 245);
    assert(dashboard.page == Tab::Controls);
    const auto sync = [&](int sensitivity = ct::DefaultTrackpadSensitivity) {
        auto status = enabled_status();
        status.trackpad_sensitivity_percent = sensitivity;
        apply(dashboard, std::move(status));
    };
    sync();
    assert(dashboard.trackpad_sensitivity.value == 100);
    const float y = Dashboard::sensitivity_row + 62;
    const float start = Dashboard::slider_start, end = Dashboard::slider_end;
    const float one = start + (end - start) / 3, one_and_half = start + (end - start) * 2 / 3;
    mouse(vr::VREvent_MouseMove, one, y);
    mouse(vr::VREvent_MouseButtonDown, one, y);
    mouse(vr::VREvent_MouseMove, one_and_half, y);
    mouse(vr::VREvent_MouseButtonUp, one_and_half, y, 4);
    sync();
    assert(dashboard.trackpad_sensitivity.value == 150 && changes.empty());
    mouse(vr::VREvent_MouseButtonUp, one_and_half, y);
    sync();
    assert(dashboard.trackpad_sensitivity.value == 150 && (changes == std::vector<int>{150}));
    sync(150);
    assert(!dashboard.trackpad_sensitivity.pending);
    const auto click = [&](float x) {
        mouse(vr::VREvent_MouseMove, x, y);
        mouse(vr::VREvent_MouseButtonDown, x, y);
        mouse(vr::VREvent_MouseButtonUp, x, y);
    };
    click(end);
    sync(200);
    click(start);
    sync(50);
    click(one);
    sync();
    assert((changes == std::vector<int>{150, 200, 50, 100}));
    assert(!dashboard.trackpad_sensitivity.pending && dashboard.trackpad_sensitivity.value == 100);
    assert(dashboard.pointer_angle.value == ct::DefaultPointerAngle);
}
void popup_dropdowns() {
    std::vector<PopupSettings> changes;
    Dashboard dashboard(
        nullptr, [&](Event event) { changes.push_back(std::get<PopupChanged>(event).settings); });
    const auto click = [&](float x, float y) {
        assert(click_at(dashboard, x, y) == Control::None);
    };
    assert(dashboard.popup.size == PopupSize::Minimal &&
           dashboard.popup.position == PopupPosition::Right);
    click(1000, Dashboard::popup_size_y + 24);
    assert(dashboard.open_dropdown == Control::PopupSize);
    click(1000, dashboard.dropdown_top() + 2 * Dashboard::popup_item_h + 20);
    assert(dashboard.open_dropdown == Control::None && dashboard.popup.size == PopupSize::Medium &&
           changes.size() == 1);
    dashboard.scroll_by(Dashboard::row_pitch);
    click(1000, Dashboard::popup_position_y + 24 - dashboard.scroll_offset());
    assert(dashboard.open_dropdown == Control::PopupPosition);
    click(1000,
          dashboard.dropdown_top() + Dashboard::popup_item_h + 20 - dashboard.scroll_offset());
    assert(dashboard.popup.position == PopupPosition::Left && changes.size() == 2 &&
           changes.back().size == PopupSize::Medium);
    click(1000, Dashboard::popup_size_y + 24 - dashboard.scroll_offset());
    click(420, 550);
    assert(dashboard.open_dropdown == Control::None && changes.size() == 2);
    dashboard.scroll_by(Dashboard::row_pitch);
    const int offset = dashboard.scroll_offset();
    assert(offset == dashboard.scroll_limit(Tab::Tracking));
    click(1000, Dashboard::popup_size_y + 24 - offset);
    assert(dashboard.open_dropdown == Control::PopupSize);
    assert(dashboard.dropdown_top() - offset >= Dashboard::view_top);
    assert(dashboard.dropdown_top() + 4 * Dashboard::popup_item_h - offset <=
           Dashboard::view_bottom);
    click(1000, dashboard.dropdown_top() + 20 - offset);
    assert(dashboard.open_dropdown == Control::None && dashboard.popup.size == PopupSize::Off &&
           dashboard.popup.position == PopupPosition::Left && changes.size() == 3);
    dashboard.page = Tab::Controls;
    assert(dashboard.hit(1000, Dashboard::popup_size_y + 24) != Control::PopupSize);
}
void popup_motion() {
    using Card = AlignmentOverlay::Card;
    Dashboard dashboard(nullptr, discard);
    AlignmentOverlay popup(nullptr, dashboard.popup, dashboard.artwork.get());
    const auto feedback = [&](double at, const char *state, const char *message, double progress) {
        popup.accept(Feedback{true, state, message, at, progress});
        dashboard.set_instruction(popup.instruction());
    };
    const auto preview = [&](const AlignmentOverlay::Frame &frame, double now, const char *path) {
        auto image = paint(popup, frame, now);
        cairo_surface_flush(image);
        assert(cairo_image_surface_get_data(image)[3] == 0);
        save_preview(image, path);
        cairo_surface_destroy(image);
    };
    dashboard.popup = {PopupSize::Minimal, PopupPosition::Left};
    feedback(10, "connecting", "Starting Frame cameras.", -1);
    assert(!popup.update(true, 10));
    const auto entering = popup.update(true, 10.08).value();
    assert(entering.opacity > 0 && entering.opacity < 1 && popup.spinning());
    const auto pill = popup.update(true, 10.16).value();
    assert(pill.shape == popup.dimensions(Card::Pill) && pill.x() == 0 &&
           pill.y() == (AlignmentOverlay::height - pill.shape.height) / 2);
    assert(pill.placement.y > 0 && pill.placement.y < .08 && pill.opacity == 1);
    preview(pill, 10.16, "build/popup-minimal-check.png");

    feedback(10.2, "error", "Tracking paused.", -1);
    assert(popup.update(true, 10.2)->shape == pill.shape && !popup.spinning());
    const auto growing = popup.update(true, 10.32).value();
    assert(growing.shape.width > pill.shape.width &&
           growing.shape.width < popup.dimensions(Card::Error).width);
    assert(growing.x() == pill.x() && growing.placement == pill.placement);
    feedback(10.4, "error", "Tracking paused.", -1);
    const auto error = popup.update(true, 10.46).value();
    assert(error.shape == popup.dimensions(Card::Error) && error.opacity == 1);
    preview(error, 10.46, "build/popup-error-check.png");

    dashboard.popup.position = PopupPosition::Right;
    assert(popup.update(true, 10.47)->placement == error.placement);
    const auto moving = popup.update(true, 10.59).value();
    assert(moving.x() > 0 && moving.placement.horizontal > error.placement.horizontal &&
           moving.shape == error.shape);
    const auto right = popup.update(true, 10.72).value();
    assert(right.x() + right.shape.width == AlignmentOverlay::width && right.y() == error.y() &&
           right.placement.x == -error.placement.x && right.placement.y == error.placement.y);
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
    dashboard.set_instruction(popup.instruction());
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
        const double unit = Overlay::meters * frame.placement.scale / Overlay::width;
        const double left = frame.placement.x + (frame.x() - Overlay::width / 2.) * unit;
        const double top = frame.placement.y + (Overlay::height / 2. - frame.y()) * unit;
        return std::array{left, left + frame.shape.width * unit, top - frame.shape.height * unit,
                          top};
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
                    assert(edges[3] < .13 && anchor.y > -.1);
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
                        assert(anchor.scale < 1);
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
    release_version(dashboard);

    const auto click = [&](float x, float y) { return click_at(dashboard, x, y); };
    const auto wheel = [&](vr::EVREventType type, float amount) {
        vr::VREvent_t event{};
        event.eventType = type;
        event.data.scroll.ydelta = amount;
        assert(dashboard.pointer(event) == Control::None);
    };
    const auto names = std::array{"Tracking", "Controls", "App"};
    const auto directory = std::filesystem::path("build/settings-groups-previews");
    for (int tab = 0; tab < int(names.size()); ++tab) {
        dashboard.page = tab == 2 ? Tab::App : Tab(tab);
        assert(dashboard.scroll_offset() == 0 && dashboard.scroll_limit(dashboard.page) > 0);
        auto start = paint(dashboard);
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
            assert(click(500, actions_y) == Control::Recenter);
            assert(click(1050, actions_y) == Control::Acquire);
        }
        const int last_row = tab == 0   ? Dashboard::popup_position_y
                             : tab == 1 ? Dashboard::keyboard_row
                                        : Dashboard::debug_log_row;
        const int last_control = last_row + Dashboard::card_height / 2;
        const auto offscreen = dashboard.hit(1050, last_control);
        assert(offscreen == Control::None || offscreen == Control::Quit);
        save_preview(start, (directory / (std::string(names[tab]) + " - Main.png")).c_str());

        wheel(tab == 1 ? vr::VREvent_ScrollSmooth : vr::VREvent_ScrollDiscrete,
              tab == 1 ? -.1f : -1.f);
        assert(dashboard.scroll_offset() > 0 &&
               dashboard.scroll_offset() < dashboard.scroll_limit(dashboard.page));
        for (int y = dashboard.scroll_offset(); y < dashboard.scroll_limit(dashboard.page);
             y += Dashboard::row_pitch)
            assert(click(Dashboard::content_right + 12, Dashboard::view_bottom - 18) ==
                   Control::None);
        const int offset = dashboard.scroll_offset();
        assert(offset == dashboard.scroll_limit(dashboard.page));
        const int visible_control = last_control - offset;
        if (tab == 0)
            assert(dashboard.hit(1050, visible_control) == Control::PopupPosition);
        if (tab == 1) {
            const int toggle_y = Dashboard::shortcuts_row + Dashboard::card_height / 2 - offset;
            assert(click(1100, toggle_y) == Control::SteamShortcuts);
            assert(click(1100, visible_control) == Control::None);
        }
        if (tab == 2)
            assert(click(1050, visible_control) == Control::SaveDebugLog);
        dashboard.hovered = Control::None;
        auto end = paint(dashboard);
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
        save_preview(end, (directory / (std::string(names[tab]) + " - Scrolled.png")).c_str());
        cairo_surface_destroy(start);
        cairo_surface_destroy(end);
        for (int y = offset; y > 0; y -= Dashboard::row_pitch)
            assert(click(Dashboard::content_right + 12, Dashboard::view_top + 18) == Control::None);
        assert(dashboard.scroll_offset() == 0);
    }
    assert(dashboard.page == Tab::App && dashboard.scroll_limit(Tab::App) > 0);
    const int online_limit = dashboard.scroll_limit(Tab::App);
    dashboard.update.reset();
    assert(dashboard.scroll_limit(Tab::App) == online_limit - Dashboard::row_pitch);
    dashboard.scroll_by(dashboard.scroll_limit(Tab::App));
    assert(click(1050, Dashboard::debug_log_row + Dashboard::card_height / 2 -
                           Dashboard::row_pitch - dashboard.scroll_offset()) ==
           Control::SaveDebugLog);
}
void dashboard_overlay_events() {
    QueuedOverlay overlay;
    std::vector<std::string> actions;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        actions.push_back(std::get<ct::ui::Action>(event).name);
    });
    const auto click = [&](float x, float y) { queue_click(dashboard, overlay, x, y); };
    click(100, 245);
    assert(dashboard.page == Tab::Controls);
    const int first_navigation_control = Dashboard::navigation_heading +
                                         Dashboard::section_heading_height +
                                         Dashboard::card_height / 2;
    click(1100, first_navigation_control);
    assert((actions == std::vector<std::string>{"steam_shortcuts"}));
    actions.clear();
    click(100, 170);
    assert(dashboard.page == Tab::Tracking);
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
    release_version(dashboard);
    const auto click = [&](float x, float y) { queue_click(dashboard, overlay, x, y); };
    const auto render = [&](const char *name) {
        auto image = paint(dashboard);
        auto path = std::filesystem::path("build/settings-groups-previews") / name;
        save_preview(image, path.c_str());
        cairo_surface_destroy(image);
    };
    click(100, 316);
    assert(dashboard.page == Tab::Bindings);
    assert(dashboard.hit(1050, Dashboard::view_bottom + 5) == Control::None);
    render("Bindings - Tracking.png");
    for (const auto group : {3, 7}) {
        const int offset = Dashboard::bindings_row(group) - Dashboard::section_heading_height -
                           Dashboard::view_top;
        dashboard.scroll_by(offset - dashboard.scroll_offset());
        dashboard.hovered = Control::None;
        render(group == 3 ? "Bindings - Navigation.png" : "Bindings - Steam Shortcuts.png");
    }
    const auto reset_row = Dashboard::bindings_row(ct::BindingCount);
    dashboard.scroll_by(dashboard.scroll_limit(dashboard.page));
    dashboard.hovered = Control::None;
    render("Bindings - Reset.png");
    const auto recenter = Dashboard::bindings_row(ct::binding_index(ct::BindingAction::Recenter)) +
                          Dashboard::card_height / 2 - dashboard.scroll_offset();
    assert(dashboard.hit(1050, recenter) ==
           Control(size_t(Control::EditBinding) + ct::binding_index(ct::BindingAction::Recenter)));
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
           Control::BindingClose);
    assert(dashboard.hit(Dashboard::back_binding_x - 1, Dashboard::back_binding_y + 20) ==
           Control::None);
    const auto apply_settings = [&](const ct::Bindings &bindings) {
        auto status = enabled_status();
        status.message = "Tracking";
        status.bindings = bindings;
        apply(dashboard, std::move(status));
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
        assert(dashboard.open_dropdown == Control::None);
    };
    select_mode(0, ct::BindingMode::Hold);
    auto values = dashboard.bindings;
    assert(values.set_mode(ct::BindingAction::Screenshot, 0, *edits.back().mode));
    values[ct::BindingAction::Screenshot][1] = 0x80 | 0x100;
    apply_settings(values);
    select_mode(1, ct::BindingMode::DoubleTap);
    assert(values.set_mode(ct::BindingAction::Screenshot, 1, *edits.back().mode));
    apply_settings(values);
    dashboard.hovered = Control::None;
    render("Bindings - Activation editor.png");
    {
        auto image = paint(dashboard);
        auto c = cairo_create(image);
        cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        const auto text = dashboard.canvas.glyphs.layout(c, "Back to Bindings", 24);
        assert(text.width < Dashboard::back_binding_w - 2 * Dashboard::padding);
        cairo_destroy(c);
        cairo_surface_destroy(image);
    }
    const auto primary = Dashboard::activation_dropdowns[0];
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    assert(dashboard.open_dropdown == primary);
    dashboard.hovered = Control::None;
    render("Bindings - Activation picker.png");
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    assert(dashboard.open_dropdown == Control::None);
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
           Control::BindingClose);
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
    assert(dashboard.page == Tab::Tracking);
    const auto realign = dashboard.binding_text(ct::BindingAction::Realign, true);
    assert(realign.find("then release") != std::string::npos &&
           realign.find("tap twice") != std::string::npos);
    assert(dashboard.binding_text(ct::BindingAction::Restart, true).find("(press)") !=
           std::string::npos);
    assert(dashboard.recovery_extra_height() == Dashboard::recovery_hint_pitch);
    const int extra = dashboard.recovery_extra_height();
    assert(dashboard.hit(1120, Dashboard::smoothing_row + extra + Dashboard::card_height / 2) ==
           Control::SmoothingUp);
    render("Tracking - Live activation hints.png");
    dashboard.scroll_by(dashboard.scroll_limit(Tab::Tracking));
    const auto position_y = dashboard.dropdown_y(Control::PopupPosition) +
                            Dashboard::card_height / 2 - dashboard.scroll_offset();
    assert(dashboard.hit(1050, position_y) == Control::PopupPosition);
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
    ControllerPointer pointer(runtime, [&](Event event) {
        dashboard.show_input_state(std::get<PointerEnabled>(event).enabled, "");
        dashboard.emit(std::move(event));
    });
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
TEST(dashboard, pointer_handoff_and_sliders) {
    pointer_handoff();
    pointer_angle_slider();
    trackpad_sensitivity_slider();
}
TEST(dashboard, popups_and_scrolling) {
    popup_dropdowns();
    popup_motion();
    popup_side_bounds();
    dashboard_scroll_and_previews();
}
TEST(dashboard, actions_and_bindings) {
    dashboard_overlay_events();
    bindings_overlay_events();
}
TEST(dashboard, paint_and_alignment) {
    Dashboard dashboard(nullptr, discard);
    const int toggle_y = Dashboard::second_row + Dashboard::card_height / 2;
    assert(dashboard.hit(320, toggle_y) == Control::Toggle);
    assert(dashboard.hit(20, 20) == Control::None && dashboard.hit(270, toggle_y) == Control::None);
    const auto down = mouse_event(vr::VREvent_MouseButtonDown, 0, 0);
    const auto up = mouse_event(vr::VREvent_MouseButtonUp, 0, 0);
    dashboard.pointer(mouse_event(vr::VREvent_MouseMove, 320, toggle_y));
    dashboard.pointer(down);
    assert(dashboard.pointer(up) == Control::Toggle && dashboard.pointer(up) == Control::None);
    dashboard.pointer(down);
    dashboard.pointer(mouse_event(vr::VREvent_FocusLeave, 0, 0));
    assert(dashboard.pointer(up) == Control::None && dashboard.hovered == Control::None);
    const AppInfo app_info{"0.1.0", false, false, false, {}};
    assert(dashboard.accept(app_info));
    const auto check_layout = [&](cairo_surface_t *surface) {
        cairo_surface_flush(surface);
        const auto check_text = [&](int x, int y, int w, int h) {
            const auto background = pixel(surface, x, y);
            int top = y + h, bottom = y - 1;
            for (int yy = y; yy < y + h; ++yy)
                for (int xx = x; xx < x + w; ++xx) {
                    if ((pixel(surface, xx, yy) & 0xffffffu) != (background & 0xffffffu)) {
                        top = std::min(top, yy);
                        bottom = std::max(bottom, yy);
                    }
                }
            if (bottom < top || std::abs((top + bottom + 1) / 2. - (y + h / 2.)) > 1)
                throw std::runtime_error("settings text is not vertically centered at " +
                                         std::to_string(x) + "," + std::to_string(y));
        };
        for (const auto &b : dashboard.buttons) {
            if ((b.page != Tab::Fixed && b.page != dashboard.page) || !dashboard.button_visible(b))
                continue;
            const int y =
                dashboard.button_y(b) - (b.page == Tab::Fixed ? 0 : dashboard.scroll_offset());
            if (b.page != Tab::Fixed &&
                (y < Dashboard::view_top || y + b.h > Dashboard::view_bottom))
                continue;
            const int inset = b.kind == Dashboard::Switch || b.kind == Dashboard::Navigation
                                  ? Dashboard::padding
                                  : Dashboard::card_gap;
            const int text_width = b.w - (b.kind == Dashboard::Switch ? 144 : 2 * inset);
            check_text(b.x + inset, y, text_width, b.h);
        }
    };
    {
        Vr runtime;
        ControllerPointer pointer(runtime, discard);
        assert(pointer.accept(KeyboardTyping{true}) && pointer.keyboard_typing);
        for (bool enabled : {false, true}) {
            pointer.enabled = enabled;
            dashboard.hovered = dashboard.pressed = Control::Toggle;
            dashboard.dirty = false;
            assert(pointer.accept(Operation::InputOff));
            dashboard.cancel_pointer();
            assert(!pointer.enabled && dashboard.hovered == Control::None &&
                   dashboard.pressed == Control::None && dashboard.dirty);
        }
        assert(pointer.accept(Controls{100, 0, {}, {}, {}, {}, {}}) && !pointer.enabled);
        assert(pointer.accept(Operation::InputToggle) && pointer.enabled);
        assert(pointer.accept(Controls{100.01, 0x80, {}, {}, {}, {}, {}}) && pointer.enabled);
        assert(pointer.accept(Operation::InputToggle) && !pointer.enabled);
    }
    auto image = paint(dashboard);
    check_layout(image);
    finish_preview(image, "build/dashboard-check.png");
    dashboard.enabled = true;
    const int action_y = Dashboard::recovery_button_y + 24 - dashboard.scroll_offset();
    assert(dashboard.hit(320, action_y) == Control::None &&
           dashboard.hit(900, action_y) == Control::None);
    dashboard.gamepad_connected = true;
    assert(dashboard.hit(320, action_y) == Control::Recenter &&
           dashboard.hit(900, action_y) == Control::Acquire);
    const int hint_y = Dashboard::recovery_hint_y + 10 - dashboard.scroll_offset();
    assert(dashboard.hit(320, hint_y) == Control::None &&
           dashboard.hit(900, hint_y) == Control::None);
    dashboard.status = "Tracking starts automatically when your gamepad connects.";
    image = paint(dashboard);
    check_layout(image);
    finish_preview(image, "build/dashboard-tracking-enabled-check.png");
    dashboard.page = Tab::Controls;
    dashboard.input_enabled = true;
    dashboard.input_state = "Laser - swipe right pad for cursor";
    image = paint(dashboard);
    check_layout(image);
    finish_preview(image, "build/dashboard-controls-check.png");
    dashboard.page = Tab::App;
    dashboard.update = ct::ui::SoftwareUpdate{"Check for a new release.", true, false, false};
    dashboard.scroll_by(dashboard.scroll_limit(Tab::App));
    const int debug_y = Dashboard::debug_logging_row + 48 - dashboard.scroll_offset();
    const int save_y = Dashboard::debug_log_row + 48 - dashboard.scroll_offset();
    const int automatic_y = Dashboard::automatic_updates_row + 48 - dashboard.scroll_offset();
    const int version_y = Dashboard::version_row + 48 - dashboard.scroll_offset();
    assert(dashboard.hit(320, debug_y) == Control::DebugLogging);
    assert(dashboard.hit(1050, save_y) == Control::None);
    assert(dashboard.accept(AppInfo{"0.1.0", true, true, true, "Saving to Downloads..."}));
    assert(dashboard.debug_recording && dashboard.hit(320, debug_y) == Control::None &&
           dashboard.hit(1050, save_y) == Control::None);
    assert(dashboard.accept(AppInfo{"0.1.0", false, true, false, "Saved in Downloads."}));
    assert(!dashboard.debug_recording && dashboard.hit(1050, save_y) == Control::SaveDebugLog);
    assert(dashboard.hit(320, automatic_y) == Control::AutomaticUpdates);
    assert(dashboard.hit(1000, version_y) == Control::CheckUpdates);
    dashboard.update->ready = true;
    assert(dashboard.hit(1000, version_y) == Control::ApplyUpdate);
    dashboard.update->busy = true;
    assert(dashboard.hit(1000, version_y) == Control::None);
    dashboard.update->ready = dashboard.update->busy = false;
    image = paint(dashboard);
    check_layout(image);
    cairo_surface_flush(image);
    for (int y = 0; y < Dashboard::height; ++y)
        for (int x = 0; x < Dashboard::width; ++x)
            if ((pixel(image, x, y) & 0xffffffu) == Palette::accent)
                assert(dashboard.hit(float(x), float(y)) != Control::None);
    finish_preview(image, "build/dashboard-app-check.png");
    assert(dashboard.accept(app_info));
    image = paint(dashboard);
    finish_preview(image, "build/dashboard-app-preview.png");
    dashboard.hovered = dashboard.hit(1080, 180);
    image = paint(dashboard);
    check_layout(image);
    cairo_surface_destroy(image);
    dashboard.hovered = Control::None;
    AlignmentOverlay alignment(nullptr, dashboard.popup, dashboard.artwork.get());
    const auto paint_alignment = [&](double now) {
        alignment.update(true, now);
        return paint(alignment, alignment.update(true, now + .26).value(), now + .26);
    };
    alignment.accept(
        {true, "palm",
         "Hold the gamepad in front of Frame, buttons up, with its top edge roughly away from you.",
         10});
    assert(alignment.visible(10.1) && !alignment.visible(10.6) && !alignment.visible(9.9));
    finish_preview(paint_alignment(10.01), "build/alignment-check.png");
    alignment.accept({});
    assert(!alignment.visible(10.1));
    struct Preview {
        const char *state, *message, *path;
        double progress;
    };
    const Preview previews[] = {
        {"realign",
         "Look ahead and point the gamepad the same way. Hold the gamepad still for a moment.",
         "build/alignment-heading-check.png", -1},
        {"restart",
         "Release View + Menu for heading correction, or keep holding to 5 seconds to restart "
         "tracking.",
         "build/alignment-restart-check.png", .5},
        {"ready",
         "Gamepad aligned. Point where you look and hold View + Menu for one second to set "
         "heading.",
         "build/alignment-ready-check.png", 1},
    };
    double time = 11;
    for (const auto &preview : previews) {
        alignment.accept({true, preview.state, preview.message, time, preview.progress});
        finish_preview(paint_alignment(time + .01), preview.path);
        ++time;
    }
}
