#include "test_harness.h"
#include "ui/alignment.h"
#include "ui/dashboard.h"
#include "ui/pointer.h"
#include "../driver/tip_cursor.h"
#include "fake_openvr.h"
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>

using namespace ct::ui;
namespace {
bool previews_enabled() {
    const auto enabled = std::getenv("CT_WRITE_PREVIEWS");
    return enabled && std::string_view(enabled) == "1";
}
void save_preview(const CairoSurface &surface, const char *path) {
    CHECK_EQ(cairo_surface_status(surface.get()), CAIRO_STATUS_SUCCESS);
    if (previews_enabled()) {
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        CHECK_EQ(cairo_surface_write_to_png(surface.get(), path), CAIRO_STATUS_SUCCESS);
    }
}
template <class Paint> CairoSurface paint_image(int width, int height, Paint paint) {
    CairoSurface image(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height),
                       cairo_surface_destroy);
    const std::unique_ptr<cairo_t, decltype(&cairo_destroy)> c(cairo_create(image.get()),
                                                               cairo_destroy);
    cairo_select_font_face(c.get(), "Motiva Sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    paint(c.get());
    cairo_surface_flush(image.get());
    return image;
}
CairoSurface paint(const Dashboard &dashboard) {
    return paint_image(Dashboard::width, Dashboard::height,
                       [&](cairo_t *c) { dashboard.paint(c); });
}
CairoSurface paint(const AlignmentOverlay &popup, const AlignmentOverlay::Frame &frame,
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
    status.short_hold_ms = ct::DefaultShortHoldMs;
    status.long_hold_ms = ct::DefaultLongHoldMs;
    return status;
}
void apply(Dashboard &dashboard, Status status) {
    CHECK(dashboard.accept(std::make_unique<Status>(std::move(status))));
}
void release_version(Dashboard &dashboard) {
    std::ifstream release("release.json");
    const std::string source{std::istreambuf_iterator<char>(release), {}};
    const auto metadata = ct::json::parse(source);
    dashboard.app_version = ct::json::string(ct::json::field(metadata.get(), "version"));
}
uint32_t pixel(const CairoSurface &image, int x, int y) {
    uint32_t value;
    std::memcpy(&value,
                cairo_image_surface_get_data(image.get()) +
                    y * cairo_image_surface_get_stride(image.get()) + 4 * x,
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
constexpr auto Move = vr::VREvent_MouseMove, Down = vr::VREvent_MouseButtonDown,
               Up = vr::VREvent_MouseButtonUp;
constexpr auto click_types = {Move, Down, Up};

void send(Dashboard &dashboard, QueuedOverlay &overlay, vr::VREvent_t event) {
    overlay.queue.push_back(event);
    dashboard.events();
}
void queue_click(Dashboard &dashboard, QueuedOverlay &overlay, float x, float y,
                 Dashboard::MouseSource source = {}) {
    for (auto type : click_types)
        overlay.queue.push_back(mouse_event(type, x, y, source.first, source.second));
    dashboard.events();
}
Control click_at(Dashboard &dashboard, float x, float y) {
    for (auto type : {Move, Down})
        CHECK_EQ(dashboard.pointer(mouse_event(type, x, y)), Control::None);
    return dashboard.pointer(mouse_event(Up, x, y));
}
void cancel(Dashboard &dashboard, QueuedOverlay &overlay, vr::EVREventType type,
            vr::TrackedDeviceIndex_t device = 0) {
    vr::VREvent_t event{};
    event.eventType = type;
    event.trackedDeviceIndex = device;
    send(dashboard, overlay, event);
}
int center(const Dashboard &dashboard, int row) {
    return row + Dashboard::card_height / 2 - dashboard.scroll_offset();
}
void pointer_angle_slider() {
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
        send(dashboard, overlay,
             mouse_event(type, point[0], point[1], source.first, source.second));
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
    CHECK(dashboard.pointer_angle.value == ct::DefaultPointerAngle);
    applied = -20;
    sync_angle(applied);
    CHECK(dashboard.pointer_angle.value == -20);
    const std::array<Dashboard::MouseSource, 2> sources{{{3, 0}, {4, 1}}};
    for (size_t index = 0; index < sources.size(); ++index) {
        const auto source = sources[index], other = sources[1 - index];
        const int initial = applied;
        auto pose = hand(initial);
        const auto center = project(pose);
        mouse(Move, source, center);
        mouse(Down, source, center);
        CHECK(dashboard.slider_drag && applied == initial && changes.size() == index);
        CHECK(std::abs(dashboard.pointer_angle.value) <= 1);

        pose[12] = index == 0 ? .12f : -.12f;
        const auto point = project(pose);
        mouse(Move, source, point);
        const int selected = dashboard.pointer_angle.value;
        CHECK((index == 0 ? selected : -selected) >= 10 && std::abs(selected) < 25);
        const auto edge = std::array{float(Dashboard::slider_end), point[1]};
        mouse(Move, other, edge);
        mouse(Up, other, edge);
        cancel(dashboard, overlay, vr::VREvent_FocusLeave, other.first);
        sync_angle(initial);
        CHECK(dashboard.slider_drag && dashboard.pointer_angle.value == selected);
        for (int repeat = 0; repeat < 2; ++repeat) {
            const auto position = project(pose);
            CHECK(position == point);
            mouse(Move, source, position);
            CHECK(applied == initial && dashboard.pointer_angle.value == selected);
        }
        mouse(Up, source, point);
        const auto released = project(pose);
        CHECK(!dashboard.slider_drag && applied == selected && changes.size() == index + 1);
        CHECK(std::abs(released[0] - point[0]) > 10 && std::abs(released[1] - point[1]) > 20);
        sync_angle(initial);
        CHECK(dashboard.pointer_angle.value == selected);
        sync_angle(selected);
        CHECK(!dashboard.pointer_angle.pending);
    }
    const auto mouse_pointer = Dashboard::MouseSource{vr::k_unTrackedDeviceIndexInvalid, 0};
    for (const auto type : {vr::VREvent_FocusLeave, vr::VREvent_OverlayHidden,
                            vr::VREvent_Modal_Cancel, vr::VREvent_DashboardDeactivated}) {
        const auto y = float(Dashboard::angle_row + Dashboard::card_height / 2);
        const int initial = applied;
        const auto x = float(initial < 0 ? Dashboard::slider_end : Dashboard::slider_start);
        mouse(Down, mouse_pointer, {x, y});
        CHECK(dashboard.slider_drag && applied == initial &&
              dashboard.pointer_angle.value != initial);
        const int selected = dashboard.pointer_angle.value;
        const auto count = changes.size();
        cancel(dashboard, overlay, type, mouse_pointer.first);
        CHECK(!dashboard.slider_drag && applied == selected && changes.size() == count + 1);
        mouse(Up, mouse_pointer, {x, y});
        CHECK(changes.size() == count + 1);
        sync_angle(selected);
    }
    const auto y = float(Dashboard::angle_row + Dashboard::card_height / 2);
    const auto x = float(Dashboard::slider_end);
    mouse(Move, sources[0], {x, y});
    mouse(Down, sources[0], {x, y});
    CHECK(dashboard.slider_drag);
    dashboard.render(false, false);
    CHECK(!dashboard.slider_drag && applied == ct::MaxPointerAngle);
    queue_click(dashboard, overlay, 100, 387, sources[1]);
    CHECK(dashboard.page == Tab::App && !dashboard.slider_drag);
}
void trackpad_sensitivity_slider() {
    QueuedOverlay overlay;
    std::vector<int> changes;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        changes.push_back(std::get<TrackpadSensitivity>(event).percent);
    });
    CHECK(dashboard.trackpad_sensitivity.value == 100);
    const auto mouse = [&](vr::EVREventType type, float x, float y, unsigned device = 3) {
        send(dashboard, overlay, mouse_event(type, x, y, device));
    };
    queue_click(dashboard, overlay, 100, 245, {3, 0});
    CHECK(dashboard.page == Tab::Controls);
    const auto sync = [&](int sensitivity = ct::DefaultTrackpadSensitivity) {
        auto status = enabled_status();
        status.trackpad_sensitivity_percent = sensitivity;
        apply(dashboard, std::move(status));
    };
    sync();
    CHECK(dashboard.trackpad_sensitivity.value == 100);
    const float y = Dashboard::sensitivity_row + 62;
    const float start = Dashboard::slider_start, end = Dashboard::slider_end;
    const float one = start + (end - start) / 3, one_and_half = start + (end - start) * 2 / 3;
    mouse(Move, one, y);
    mouse(Down, one, y);
    mouse(Move, one_and_half, y);
    mouse(Up, one_and_half, y, 4);
    sync();
    CHECK(dashboard.trackpad_sensitivity.value == 150 && changes.empty());
    mouse(Up, one_and_half, y);
    sync();
    CHECK(dashboard.trackpad_sensitivity.value == 150 && (changes == std::vector<int>{150}));
    sync(150);
    CHECK(!dashboard.trackpad_sensitivity.pending);
    for (const auto &[x, expected] : {std::pair{end, 200}, {start, 50}, {one, 100}}) {
        queue_click(dashboard, overlay, x, y, {3, 0});
        sync(expected);
    }
    CHECK((changes == std::vector<int>{150, 200, 50, 100}));
    CHECK(!dashboard.trackpad_sensitivity.pending && dashboard.trackpad_sensitivity.value == 100);
    CHECK(dashboard.pointer_angle.value == ct::DefaultPointerAngle);
}
void hold_duration_sliders() {
    std::vector<std::pair<int, int>> changes;
    Dashboard dashboard(nullptr, [&](ct::ui::Event event) {
        const auto hold = std::get<ct::ui::HoldDurations>(event);
        changes.emplace_back(hold.short_hold_ms, hold.long_hold_ms);
    });
    const auto sync = [&](int short_ms = ct::DefaultShortHoldMs,
                          int long_ms = ct::DefaultLongHoldMs) {
        auto status = enabled_status();
        status.short_hold_ms = short_ms;
        status.long_hold_ms = long_ms;
        apply(dashboard, std::move(status));
    };
    const auto mouse = [&](vr::EVREventType type, float x, float y) {
        CHECK(dashboard.pointer(mouse_event(type, x, y, 3)) == Control::None);
    };
    const auto drag = [&](const Dashboard::Slider &slider, int value) {
        const float y = float(slider.row + 62 - dashboard.scroll_offset());
        const int minimum = dashboard.slider_min(slider);
        const int maximum = dashboard.slider_max(slider);
        const float x = float(Dashboard::slider_start) +
                        float(Dashboard::slider_end - Dashboard::slider_start) *
                            float(value - minimum) / float(maximum - minimum);
        mouse(Move, x, y);
        mouse(Down, x, y);
        CHECK(dashboard.slider_drag && dashboard.slider_drag->slider == &slider);
        mouse(Up, x, y);
        CHECK(!dashboard.slider_drag);
    };
    dashboard.page = Tab::Controls;
    sync();
    CHECK(dashboard.short_hold.value == 1000 && dashboard.long_hold.value == 5000);
    CHECK(dashboard.hold_timings().short_seconds() == 1 &&
          dashboard.hold_timings().long_seconds() == 5);
    CHECK(dashboard.hit(1000, Dashboard::short_hold_row + 48) == Control::ShortHold);
    dashboard.page = Tab::Tracking;
    CHECK(dashboard.hit(1000, Dashboard::short_hold_row + 48) != Control::ShortHold);
    dashboard.page = Tab::Controls;
    drag(dashboard.short_hold, 500);
    CHECK(changes.size() == 1 && changes[0] == std::make_pair(500, 5000));
    CHECK(dashboard.short_hold.value == 500 &&
          dashboard.pending_holds == std::make_pair(500, 5000));
    sync();
    CHECK(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 5000 &&
          dashboard.pending_holds == std::make_pair(500, 5000));
    sync(500, 5000);
    CHECK(dashboard.short_hold.value == 500 && !dashboard.pending_holds);
    drag(dashboard.long_hold, 1500);
    CHECK(changes.size() == 2 && changes[1] == std::make_pair(500, 1500));
    sync(500, 1500);
    CHECK(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 1500 &&
          !dashboard.pending_holds);
    dashboard.hovered = Control::None;
    save_preview(paint(dashboard), "build/hold-durations-check.png");
    dashboard.page = Tab::Tracking;
    dashboard.hovered = Control::None;
    save_preview(paint(dashboard), "build/hold-durations-hints-check.png");
    dashboard.page = Tab::Controls;
    drag(dashboard.long_hold, dashboard.slider_min(dashboard.long_hold));
    CHECK(changes.size() == 3 && changes[2] == std::make_pair(500, 600));
    sync(500, 600);
    CHECK(!dashboard.pending_holds && dashboard.long_hold.value == 600);
    sync(500, 1500);
    CHECK(dashboard.long_hold.value == 1500);
    drag(dashboard.short_hold, dashboard.slider_max(dashboard.short_hold));
    CHECK(changes.size() == 4 && changes[3] == std::make_pair(1400, 1500));
    sync(1400, 1500);
    sync();
    CHECK(dashboard.short_hold.value == 1000 && dashboard.long_hold.value == 5000);
    dashboard.hovered = Control::None;
    save_preview(paint(dashboard), "build/hold-durations-default-check.png");

    sync(500, 1500);
    CHECK(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 1500);
    drag(dashboard.short_hold, 1000);
    CHECK(changes.size() == 5 && changes[4] == std::make_pair(1000, 1500));
    CHECK(dashboard.pending_holds == std::make_pair(1000, 1500));
    drag(dashboard.short_hold, 500);
    CHECK(changes.size() == 6 && changes[5] == std::make_pair(500, 1500));
    CHECK(dashboard.pending_holds == std::make_pair(500, 1500));
    sync(500, 1500);
    CHECK(!dashboard.pending_holds);
    drag(dashboard.long_hold, 600);
    CHECK(changes.size() == 7 && changes[6] == std::make_pair(500, 600));
    CHECK(dashboard.pending_holds == std::make_pair(500, 600));
    sync(1000, 1500);
    CHECK(dashboard.short_hold.value == 500 && dashboard.long_hold.value == 600 &&
          dashboard.pending_holds == std::make_pair(500, 600));
    sync(500, 600);
    CHECK(!dashboard.pending_holds);

    const float short_y = float(Dashboard::short_hold_row + 62 - dashboard.scroll_offset());
    const int short_minimum = dashboard.slider_min(dashboard.short_hold);
    const int short_maximum = dashboard.slider_max(dashboard.short_hold);
    const float short_x = float(Dashboard::slider_start) +
                          float(Dashboard::slider_end - Dashboard::slider_start) *
                              float(400 - short_minimum) / float(short_maximum - short_minimum);
    mouse(Move, short_x, short_y);
    mouse(Down, short_x, short_y);
    CHECK(dashboard.slider_drag && dashboard.slider_drag->slider == &dashboard.short_hold);
    CHECK(dashboard.short_hold.value == 400);
    sync(300, 2000);
    CHECK(dashboard.short_hold.value == 400 && dashboard.long_hold.value == 600);
    mouse(Up, short_x, short_y);
    CHECK(!dashboard.slider_drag);
    CHECK(changes.size() == 8 && changes[7] == std::make_pair(400, 600));
    CHECK(dashboard.pending_holds == std::make_pair(400, 600));
    sync(400, 600);
    CHECK(!dashboard.pending_holds);
}
void popup_dropdowns() {
    std::vector<PopupSettings> changes;
    Dashboard dashboard(
        nullptr, [&](Event event) { changes.push_back(std::get<PopupChanged>(event).settings); });
    const auto click = [&](float x, float y) { CHECK(click_at(dashboard, x, y) == Control::None); };
    CHECK(dashboard.popup.size == PopupSize::Minimal &&
          dashboard.popup.position == PopupPosition::Right);
    click(1000, Dashboard::popup_size_y + 24);
    CHECK(dashboard.open_dropdown == Control::PopupSize);
    click(1000, dashboard.dropdown_top() + 2 * Dashboard::popup_item_h + 20);
    CHECK(dashboard.open_dropdown == Control::None && dashboard.popup.size == PopupSize::Medium &&
          changes.size() == 1);
    dashboard.scroll_by(Dashboard::row_pitch);
    click(1000, Dashboard::popup_position_y + 24 - dashboard.scroll_offset());
    CHECK(dashboard.open_dropdown == Control::PopupPosition);
    click(1000,
          dashboard.dropdown_top() + Dashboard::popup_item_h + 20 - dashboard.scroll_offset());
    CHECK(dashboard.popup.position == PopupPosition::Left && changes.size() == 2 &&
          changes.back().size == PopupSize::Medium);
    click(1000, Dashboard::popup_size_y + 24 - dashboard.scroll_offset());
    click(420, 550);
    CHECK(dashboard.open_dropdown == Control::None && changes.size() == 2);
    dashboard.scroll_by(Dashboard::row_pitch);
    const int offset = dashboard.scroll_offset();
    CHECK(offset == dashboard.scroll_limit(Tab::Tracking));
    click(1000, Dashboard::popup_size_y + 24 - offset);
    CHECK(dashboard.open_dropdown == Control::PopupSize);
    CHECK(dashboard.dropdown_top() - offset >= Dashboard::view_top);
    CHECK(dashboard.dropdown_top() + 4 * Dashboard::popup_item_h - offset <=
          Dashboard::view_bottom);
    click(1000, dashboard.dropdown_top() + 20 - offset);
    CHECK(dashboard.open_dropdown == Control::None && dashboard.popup.size == PopupSize::Off &&
          dashboard.popup.position == PopupPosition::Left && changes.size() == 3);
    dashboard.page = Tab::Controls;
    CHECK(dashboard.hit(1000, Dashboard::popup_size_y + 24) != Control::PopupSize);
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
        cairo_surface_flush(image.get());
        CHECK(cairo_image_surface_get_data(image.get())[3] == 0);
        save_preview(image, path);
    };
    dashboard.popup = {PopupSize::Minimal, PopupPosition::Left};
    feedback(10, "connecting", "Starting Frame cameras.", -1);
    CHECK(!popup.update(true, 10));
    const auto entering = popup.update(true, 10.08).value();
    CHECK(entering.opacity > 0 && entering.opacity < 1 && popup.spinning());
    const auto pill = popup.update(true, 10.16).value();
    CHECK(pill.shape == popup.dimensions(Card::Pill) && pill.x() == 0 &&
          pill.y() == (AlignmentOverlay::height - pill.shape.height) / 2);
    CHECK(pill.placement.y > 0 && pill.placement.y < .08 && pill.opacity == 1);
    preview(pill, 10.16, "build/popup-minimal-check.png");

    feedback(10.2, "error", "Tracking paused.", -1);
    CHECK(popup.update(true, 10.2)->shape == pill.shape && !popup.spinning());
    const auto growing = popup.update(true, 10.32).value();
    CHECK(growing.shape.width > pill.shape.width &&
          growing.shape.width < popup.dimensions(Card::Error).width);
    CHECK(growing.x() == pill.x() && growing.placement == pill.placement);
    feedback(10.4, "error", "Tracking paused.", -1);
    const auto error = popup.update(true, 10.46).value();
    CHECK(error.shape == popup.dimensions(Card::Error) && error.opacity == 1);
    preview(error, 10.46, "build/popup-error-check.png");

    dashboard.popup.position = PopupPosition::Right;
    CHECK(popup.update(true, 10.47)->placement == error.placement);
    const auto moving = popup.update(true, 10.59).value();
    CHECK(moving.x() > 0 && moving.placement.horizontal > error.placement.horizontal &&
          moving.shape == error.shape);
    const auto right = popup.update(true, 10.72).value();
    CHECK(right.x() + right.shape.width == AlignmentOverlay::width && right.y() == error.y() &&
          right.placement.x == -error.placement.x && right.placement.y == error.placement.y);
    CHECK(right.transform().m[2][3] == -AlignmentOverlay::depth);

    dashboard.status_attention = true;
    dashboard.status = "Camera worker stopped. Retrying.";
    dashboard.popup.size = PopupSize::Off;
    CHECK(!popup.update(true, 10.73) && dashboard.tracking_status() == dashboard.status);
    feedback(10.75, "realign", "Point forward. Hold View + Menu.", .2);
    CHECK(!popup.update(true, 10.76) && dashboard.tracking_instruction.find("Point forward") == 0);
    dashboard.status_attention = false;
    CHECK(dashboard.tracking_status() == dashboard.tracking_instruction);

    dashboard.popup = {PopupSize::Minimal, PopupPosition::Center};
    popup.update(true, 10.8);
    CHECK(popup.update(true, 10.96)->shape == popup.dimensions(Card::Guide));
    feedback(10.97, "restart", "Keep holding View + Menu to restart.", .8);
    CHECK(popup.update(true, 10.98)->shape == popup.dimensions(Card::Guide) && !popup.spinning());
    feedback(11., "ready", "Gamepad aligned.", 1);
    popup.update(true, 11.);
    CHECK(popup.update(true, 11.25)->shape == pill.shape);
    popup.hide();
    dashboard.set_instruction(popup.instruction());
    CHECK(popup.update(true, 11.26)->opacity == 1);
    const double fading = popup.update(true, 11.35)->opacity;
    CHECK(fading > 0 && fading < 1 && !popup.update(true, 11.45));
    CHECK(dashboard.tracking_instruction.empty());

    dashboard.popup.size = PopupSize::Medium;
    feedback(12, "palm", "Hold the gamepad in front of Frame.", -1);
    popup.update(true, 12.);
    const auto medium = popup.update(true, 12.2).value();
    CHECK(medium.shape == popup.dimensions(Card::Medium) && medium.x() > 0 && medium.y() > 0);
    CHECK(medium.transform().m[0][3] == 0 && medium.transform().m[1][3] == -.24f);
    dashboard.popup.size = PopupSize::Large;
    popup.update(true, 12.21);
    const auto large = popup.update(true, 12.46).value();
    CHECK(large.shape == popup.dimensions(Card::Large) && large.x() == 0 && large.y() == 0);
    CHECK(!popup.update(false, 12.47));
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
    CHECK(narrow.half_width > .14 && narrow.half_width < .20 && narrow.top < .12);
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
                    CHECK(edges[0] >= -view.half_width - epsilon &&
                          edges[1] <= view.half_width + epsilon &&
                          edges[2] >= view.bottom - epsilon && edges[3] <= view.top + epsilon);
                    const double center = (edges[0] + edges[1]) / 2;
                    CHECK((side == PopupPosition::Left ? -center : center) >= .03);
                    CHECK(edges[3] < .13 && anchor.y > -.1);
                    return side == PopupPosition::Left ? edges[0] : edges[1];
                };
                if (size == PopupSize::Minimal) {
                    const double edge = check(Card::Pill);
                    CHECK(std::abs(edge - check(Card::Guide)) < epsilon);
                    CHECK(std::abs(edge - check(Card::Error)) < epsilon);
                    CHECK(std::abs(edge) <= .29 + epsilon);
                } else {
                    check(size == PopupSize::Medium ? Card::Medium : Card::Large);
                    if (view.half_width == narrow.half_width)
                        CHECK(anchor.scale < 1);
                }
            }
        }
    }
    CHECK((Overlay::anchor(PopupPosition::Center, PopupSize::Large, narrow) ==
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
        CHECK(dashboard.pointer(event) == Control::None);
    };
    const struct {
        Tab page;
        const char *name;
        int last;
        Control visible;
        std::array<int, 3> rows;
    } tabs[] = {
        {Tab::Tracking,
         "Tracking",
         Dashboard::popup_position_y,
         Control::PopupPosition,
         {Dashboard::first_row, Dashboard::second_row, Dashboard::smoothing_row}},
        {Tab::Controls,
         "Controls",
         Dashboard::keyboard_row,
         Control::None,
         {Dashboard::first_row, Dashboard::angle_row, Dashboard::sensitivity_row}},
        {Tab::App,
         "App",
         Dashboard::debug_log_row,
         Control::SaveDebugLog,
         {Dashboard::first_row, Dashboard::second_row, Dashboard::version_row}},
    };
    const auto directory = std::filesystem::path("build/settings-groups-previews");
    for (const auto &[tab, name, last, visible, rows] : tabs) {
        dashboard.page = tab;
        CHECK(dashboard.scroll_offset() == 0 && dashboard.scroll_limit(dashboard.page) > 0);
        auto start = paint(dashboard);
        const int edge = Dashboard::content_right - 4;
        const auto card = pixel(start, edge, Dashboard::first_row);
        const auto gap = pixel(start, edge, Dashboard::first_row + Dashboard::card_height);
        CHECK(card != gap);
        for (int row : rows) {
            CHECK_EQ(pixel(start, edge, row + Dashboard::card_height - 1), card);
            CHECK_EQ(pixel(start, edge, row + Dashboard::card_height), gap);
        }
        if (tab == Tab::Tracking) {
            const int x = Dashboard::inner_x + 4;
            CHECK_EQ(pixel(start, x, Dashboard::recovery_row - 1), gap);
            CHECK_EQ(pixel(start, x, Dashboard::recovery_button_y - 1), card);
            CHECK(pixel(start, x, Dashboard::recovery_button_y) != card);
            CHECK_EQ(pixel(start, x, Dashboard::recovery_bottom - 1), card);
            CHECK_EQ(pixel(start, x, Dashboard::recovery_bottom), gap);
            const int actions_y = Dashboard::recovery_button_y + Dashboard::control_height / 2;
            CHECK(click(500, actions_y) == Control::Recenter);
            CHECK(click(1050, actions_y) == Control::Acquire);
        }
        const int last_control = center(dashboard, last);
        const auto offscreen = dashboard.hit(1050, last_control);
        CHECK(offscreen == Control::None || offscreen == Control::Quit);
        save_preview(start, (directory / (std::string(name) + " - Main.png")).c_str());

        wheel(tab == Tab::Controls ? vr::VREvent_ScrollSmooth : vr::VREvent_ScrollDiscrete,
              tab == Tab::Controls ? -.1f : -1.f);
        CHECK(dashboard.scroll_offset() > 0 &&
              dashboard.scroll_offset() < dashboard.scroll_limit(dashboard.page));
        for (int y = dashboard.scroll_offset(); y < dashboard.scroll_limit(dashboard.page);
             y += Dashboard::row_pitch)
            CHECK(click(Dashboard::content_right + 12, Dashboard::view_bottom - 18) ==
                  Control::None);
        const int offset = dashboard.scroll_offset();
        CHECK(offset == dashboard.scroll_limit(dashboard.page));
        const int visible_control = center(dashboard, last);
        if (tab == Tab::Controls)
            CHECK_EQ(click(1100, center(dashboard, Dashboard::shortcuts_row)),
                     Control::SteamShortcuts);
        CHECK_EQ(tab == Tab::Tracking ? dashboard.hit(1050, visible_control)
                                      : click(tab == Tab::Controls ? 1100 : 1050, visible_control),
                 visible);
        dashboard.hovered = Control::None;
        auto end = paint(dashboard);
        const int x = Dashboard::content_x + 4;
        CHECK_EQ(pixel(end, x, Dashboard::view_bottom - Dashboard::card_gap - 1), card);
        CHECK_EQ(pixel(end, x, Dashboard::view_bottom), gap);
        const size_t stride = cairo_image_surface_get_stride(start.get());
        const auto original = cairo_image_surface_get_data(start.get());
        const auto scrolled = cairo_image_surface_get_data(end.get());
        for (const auto &[first, last] :
             {std::pair{0, Dashboard::view_top}, {Dashboard::view_bottom, Dashboard::height}})
            CHECK(std::memcmp(original + stride * first, scrolled + stride * first,
                              stride * (last - first)) == 0);
        save_preview(end, (directory / (std::string(name) + " - Scrolled.png")).c_str());
        for (int y = offset; y > 0; y -= Dashboard::row_pitch)
            CHECK(click(Dashboard::content_right + 12, Dashboard::view_top + 18) == Control::None);
        CHECK(dashboard.scroll_offset() == 0);
    }
    CHECK(dashboard.page == Tab::App && dashboard.scroll_limit(Tab::App) > 0);
    const int online_limit = dashboard.scroll_limit(Tab::App);
    dashboard.update.reset();
    CHECK(dashboard.scroll_limit(Tab::App) == online_limit - Dashboard::row_pitch);
    dashboard.scroll_by(dashboard.scroll_limit(Tab::App));
    CHECK(click(1050, Dashboard::debug_log_row + Dashboard::card_height / 2 - Dashboard::row_pitch -
                          dashboard.scroll_offset()) == Control::SaveDebugLog);
}
void dashboard_overlay_events() {
    QueuedOverlay overlay;
    std::vector<std::string> actions;
    Dashboard dashboard(&overlay, [&](ct::ui::Event event) {
        actions.push_back(std::get<ct::ui::Action>(event).name);
    });
    const auto click = [&](float x, float y) { queue_click(dashboard, overlay, x, y); };
    click(100, 245);
    CHECK(dashboard.page == Tab::Controls);
    dashboard.scroll_by(dashboard.scroll_limit(Tab::Controls));
    const int first_navigation_control =
        Dashboard::shortcuts_row + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1100, first_navigation_control);
    CHECK((actions == std::vector<std::string>{"steam_shortcuts"}));
    actions.clear();
    click(100, 170);
    CHECK(dashboard.page == Tab::Tracking);
    click(1100, Dashboard::second_row + Dashboard::card_height / 2);
    CHECK((actions == std::vector<std::string>{"toggle"}));
    click(1120, Dashboard::smoothing_row + Dashboard::card_height / 2);
    CHECK(actions.back() == "smoothing_up");
    const int button =
        Dashboard::recovery_button_y + Dashboard::control_height / 2 - dashboard.scroll_offset();
    const int hint = Dashboard::recovery_hint_y + Dashboard::recovery_hint_height / 2 -
                     dashboard.scroll_offset();
    click(500, button);
    CHECK(actions.size() == 2);
    dashboard.enabled = dashboard.gamepad_connected = true;
    click(500, hint);
    CHECK(actions.size() == 2);
    click(500, button);
    click(1000, button);
    CHECK((actions == std::vector<std::string>{"toggle", "smoothing_up", "recenter", "acquire"}));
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
        if (previews_enabled())
            save_preview(paint(dashboard),
                         (std::filesystem::path("build/settings-groups-previews") / name).c_str());
    };
    click(100, 316);
    CHECK(dashboard.page == Tab::Bindings);
    CHECK(dashboard.hit(1050, Dashboard::view_bottom + 5) == Control::None);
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
    CHECK(dashboard.hit(1050, recenter) ==
          Control(size_t(Control::EditBinding) + ct::binding_index(ct::BindingAction::Recenter)));
    const int reset_y = reset_row + Dashboard::card_height / 2 - dashboard.scroll_offset();
    click(1050, reset_y);
    CHECK(edits.empty() && dashboard.confirm_binding_reset);
    click(1050, reset_y);
    CHECK(edits.size() == 1 && edits.back().kind == "reset_all");
    const size_t screenshot = ct::binding_index(ct::BindingAction::Screenshot);
    const int edit_y = Dashboard::bindings_row(screenshot) + Dashboard::card_height / 2 -
                       dashboard.scroll_offset();
    click(1050, edit_y);
    CHECK(dashboard.editing_binding == ct::BindingAction::Screenshot);
    CHECK(dashboard.scroll_offset() == 0);
    const int list_scroll = dashboard.bindings_scroll;
    CHECK(dashboard.hit(Dashboard::back_binding_x + 12, Dashboard::back_binding_y + 20) ==
          Control::BindingClose);
    CHECK(dashboard.hit(Dashboard::back_binding_x - 1, Dashboard::back_binding_y + 20) ==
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
        CHECK(dashboard.open_dropdown == id);
        const int option = dashboard.dropdown_top() - dashboard.scroll_offset() +
                           (int(mode) - 1) * Dashboard::popup_item_h + Dashboard::popup_item_h / 2;
        click(1050, option);
        CHECK(edits.back().kind == "activation" && edits.back().mode == mode &&
              edits.back().slot == slot);
        CHECK(dashboard.open_dropdown == Control::None);
    };
    select_mode(0, ct::BindingMode::Hold);
    auto values = dashboard.bindings;
    CHECK(values.set_mode(ct::BindingAction::Screenshot, 0, *edits.back().mode));
    values[ct::BindingAction::Screenshot][1] = 0x80 | 0x100;
    apply_settings(values);
    select_mode(1, ct::BindingMode::DoubleTap);
    CHECK(values.set_mode(ct::BindingAction::Screenshot, 1, *edits.back().mode));
    apply_settings(values);
    dashboard.hovered = Control::None;
    render("Bindings - Activation editor.png");
    {
        paint_image(1, 1, [&](cairo_t *c) {
            const auto text = dashboard.canvas.glyphs.layout(c, "Back to Bindings", 24);
            CHECK(text.width < Dashboard::back_binding_w - 2 * Dashboard::padding);
        });
    }
    const auto primary = Dashboard::activation_dropdowns[0];
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    CHECK(dashboard.open_dropdown == primary);
    dashboard.hovered = Control::None;
    render("Bindings - Activation picker.png");
    click(1050, dashboard.dropdown_y(primary) + Dashboard::card_height / 2);
    CHECK(dashboard.open_dropdown == Control::None);
    const int slot_y = dashboard.binding_edit_row(1) + Dashboard::card_height / 2;
    click(1050, slot_y);
    CHECK(edits.back().kind == "capture" && edits.back().slot == 1);
    cancel(dashboard, overlay, vr::VREvent_OverlayHidden);
    CHECK(edits.back().kind == "cancel" && !dashboard.capture_pending);
    click(830, dashboard.binding_edit_row(0) + Dashboard::card_height / 2);
    CHECK(edits.back().kind == "clear" && edits.back().slot == 0);
    dashboard.scroll_by(dashboard.scroll_limit(dashboard.page));
    const int last_y = center(dashboard, dashboard.bindings_last_row());
    click(1050, last_y);
    CHECK(edits.back().kind == "reset");
    CHECK(dashboard.hit(Dashboard::back_binding_x + 12, Dashboard::back_binding_y + 20) ==
          Control::BindingClose);
    const int alternate_y = center(dashboard, dashboard.binding_edit_row(2));
    click(1050, alternate_y);
    CHECK(edits.back().kind == "capture" && edits.back().slot == 2);
    click(Dashboard::back_binding_x + 120, Dashboard::back_binding_y + 26);
    CHECK(!dashboard.editing_binding && !dashboard.capture_pending &&
          edits.back().kind == "cancel");
    CHECK(dashboard.scroll_offset() == list_scroll);

    values[ct::BindingAction::Realign] = {0x4040, 0x80 | 0x20000, 0};
    values[ct::BindingAction::Restart] = {0x40000, 0, 0};
    CHECK(values.set_mode(ct::BindingAction::Realign, 1, ct::BindingMode::DoubleTap));
    CHECK(values.set_mode(ct::BindingAction::Restart, 0, ct::BindingMode::Press));
    apply_settings(values);
    click(100, 169);
    CHECK(dashboard.page == Tab::Tracking);
    const auto realign = dashboard.binding_text(ct::BindingAction::Realign, true);
    CHECK(realign.find("then release") != std::string::npos &&
          realign.find("tap twice") != std::string::npos);
    CHECK(dashboard.binding_text(ct::BindingAction::Restart, true).find("(press)") !=
          std::string::npos);
    CHECK(dashboard.recovery_extra_height() == Dashboard::recovery_hint_pitch);
    const int extra = dashboard.recovery_extra_height();
    CHECK(dashboard.hit(1120, Dashboard::smoothing_row + extra + Dashboard::card_height / 2) ==
          Control::SmoothingUp);
    render("Tracking - Live activation hints.png");
    dashboard.scroll_by(dashboard.scroll_limit(Tab::Tracking));
    const auto position_y = dashboard.dropdown_y(Control::PopupPosition) +
                            Dashboard::card_height / 2 - dashboard.scroll_offset();
    CHECK(dashboard.hit(1050, position_y) == Control::PopupPosition);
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
        CHECK(property == vr::Prop_ControllerType_String && size > name.size());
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
        CHECK(device == 1 || device == 3);
        return device + 100;
    }
    static int read(uint64_t root, Input::PathRead *batch, uint32_t count) {
        CHECK(count == 1 && root >= 101 && root <= 103);
        CHECK(batch->size == sizeof(Input::InputValue) &&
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
        CHECK(GripInput::reads && pointer.grip_known == ((1ull << 1) | (1ull << 3)));
        GripInput::down = 1ull << device;
        poll();
        poll();
        CHECK(!pointer.enabled && !dashboard.input_enabled && events == std::vector<bool>{false});
        CHECK(pointer.accept(ct::ui::Operation::InputToggle));
        CHECK(pointer.enabled);
        CHECK(events == (std::vector<bool>{false, true}));
        poll();
        poll();
        CHECK(pointer.enabled);
        GripInput::down = 0;
        poll();
        CHECK(pointer.enabled);
    }
    const auto rejected = [&](auto &field, auto invalid) {
        const auto saved = std::exchange(field, invalid);
        GripInput::down = 1ull << 1;
        poll();
        CHECK(pointer.enabled && pointer.grip_known == 0);
        GripInput::down = 0;
        field = saved;
    };
    for (auto field : {&GripInput::tag, &GripInput::size, &GripInput::type, &GripInput::visibility})
        rejected(*field, *field + 1);
    rejected(GripInput::invalid_boolean, 2);
    rejected(GripInput::result, 1);
    rejected(GripInput::error, 1);
    rejected(system.type, "");
    rejected(system.error, vr::TrackedProp_UnknownProperty);
    rejected(system.device_class, vr::TrackedDeviceClass_HMD);
    rejected(system.connected, false);
    GripInput::down = 1ull << 1;
    poll();
    CHECK(pointer.enabled);
    GripInput::down = 0;
    poll();
    GripInput::down = 1ull << 1;
    poll();
    CHECK(!pointer.enabled);
}

} // namespace
TEST(dashboard, pointer_handoff_and_sliders) {
    pointer_handoff();
    pointer_angle_slider();
    trackpad_sensitivity_slider();
    hold_duration_sliders();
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
    CHECK(dashboard.hit(320, toggle_y) == Control::Toggle);
    CHECK(dashboard.hit(20, 20) == Control::None && dashboard.hit(270, toggle_y) == Control::None);
    const auto down = mouse_event(Down, 0, 0);
    const auto up = mouse_event(Up, 0, 0);
    dashboard.pointer(mouse_event(Move, 320, toggle_y));
    dashboard.pointer(down);
    CHECK(dashboard.pointer(up) == Control::Toggle && dashboard.pointer(up) == Control::None);
    dashboard.pointer(down);
    dashboard.pointer(mouse_event(vr::VREvent_FocusLeave, 0, 0));
    CHECK(dashboard.pointer(up) == Control::None && dashboard.hovered == Control::None);
    const AppInfo app_info{"0.1.0", false, false, false, {}};
    CHECK(dashboard.accept(app_info));
    const auto check_layout = [&](const CairoSurface &surface) {
        cairo_surface_flush(surface.get());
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
        CHECK(pointer.accept(KeyboardTyping{true}) && pointer.keyboard_typing);
        for (bool enabled : {false, true}) {
            pointer.enabled = enabled;
            dashboard.hovered = dashboard.pressed = Control::Toggle;
            dashboard.dirty = false;
            CHECK(pointer.accept(Operation::InputOff));
            dashboard.cancel_pointer();
            CHECK(!pointer.enabled && dashboard.hovered == Control::None &&
                  dashboard.pressed == Control::None && dashboard.dirty);
        }
        CHECK(pointer.accept(Controls{100, 0, {}, {}, {}, {}, {}}) && !pointer.enabled);
        CHECK(pointer.accept(Operation::InputToggle) && pointer.enabled);
        CHECK(pointer.accept(Controls{100.01, 0x80, {}, {}, {}, {}, {}}) && pointer.enabled);
        CHECK(pointer.accept(Operation::InputToggle) && !pointer.enabled);
    }
    const auto check_preview = [&](const char *path) {
        auto image = paint(dashboard);
        check_layout(image);
        save_preview(image, path);
    };
    check_preview("build/dashboard-check.png");
    dashboard.enabled = true;
    const int action_y = Dashboard::recovery_button_y + 24 - dashboard.scroll_offset();
    CHECK(dashboard.hit(320, action_y) == Control::None &&
          dashboard.hit(900, action_y) == Control::None);
    dashboard.gamepad_connected = true;
    CHECK(dashboard.hit(320, action_y) == Control::Recenter &&
          dashboard.hit(900, action_y) == Control::Acquire);
    const int hint_y = Dashboard::recovery_hint_y + 10 - dashboard.scroll_offset();
    CHECK(dashboard.hit(320, hint_y) == Control::None &&
          dashboard.hit(900, hint_y) == Control::None);
    dashboard.status = "Tracking starts automatically when your gamepad connects.";
    check_preview("build/dashboard-tracking-enabled-check.png");
    dashboard.page = Tab::Controls;
    dashboard.input_enabled = true;
    dashboard.input_state = "Laser - swipe right pad for cursor";
    check_preview("build/dashboard-controls-check.png");
    dashboard.page = Tab::App;
    dashboard.update = ct::ui::SoftwareUpdate{"Check for a new release.", true, false, false};
    dashboard.scroll_by(dashboard.scroll_limit(Tab::App));
    const int debug_y = Dashboard::debug_logging_row + 48 - dashboard.scroll_offset();
    const int save_y = Dashboard::debug_log_row + 48 - dashboard.scroll_offset();
    const int automatic_y = Dashboard::automatic_updates_row + 48 - dashboard.scroll_offset();
    const int version_y = Dashboard::version_row + 48 - dashboard.scroll_offset();
    CHECK(dashboard.hit(320, debug_y) == Control::DebugLogging);
    CHECK(dashboard.hit(1050, save_y) == Control::None);
    CHECK(dashboard.accept(AppInfo{"0.1.0", true, true, true, "Saving to Downloads..."}));
    CHECK(dashboard.debug_recording && dashboard.hit(320, debug_y) == Control::None &&
          dashboard.hit(1050, save_y) == Control::None);
    CHECK(dashboard.accept(AppInfo{"0.1.0", false, true, false, "Saved in Downloads."}));
    CHECK(!dashboard.debug_recording && dashboard.hit(1050, save_y) == Control::SaveDebugLog);
    CHECK(dashboard.hit(320, automatic_y) == Control::AutomaticUpdates);
    CHECK(dashboard.hit(1000, version_y) == Control::CheckUpdates);
    dashboard.update->ready = true;
    CHECK(dashboard.hit(1000, version_y) == Control::ApplyUpdate);
    dashboard.update->busy = true;
    CHECK(dashboard.hit(1000, version_y) == Control::None);
    dashboard.update->ready = dashboard.update->busy = false;
    auto image = paint(dashboard);
    check_layout(image);
    cairo_surface_flush(image.get());
    for (int y = 0; y < Dashboard::height; ++y)
        for (int x = 0; x < Dashboard::width; ++x)
            if ((pixel(image, x, y) & 0xffffffu) == Palette::accent)
                CHECK(dashboard.hit(float(x), float(y)) != Control::None);
    save_preview(image, "build/dashboard-app-check.png");
    CHECK(dashboard.accept(app_info));
    if (previews_enabled())
        save_preview(paint(dashboard), "build/dashboard-app-preview.png");
    dashboard.hovered = dashboard.hit(1080, 180);
    image = paint(dashboard);
    check_layout(image);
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
    CHECK(alignment.visible(10.1) && !alignment.visible(10.6) && !alignment.visible(9.9));
    save_preview(paint_alignment(10.01), "build/alignment-check.png");
    alignment.accept({});
    CHECK(!alignment.visible(10.1));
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
        save_preview(paint_alignment(time + .01), preview.path);
        ++time;
    }
}
