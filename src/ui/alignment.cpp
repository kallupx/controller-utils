#include "alignment.h"
#include "vr.h"

namespace ct::ui {
bool AlignmentOverlay::Shape::operator!=(const Shape &other) const {
    return std::tie(width, height, radius) != std::tie(other.width, other.height, other.radius);
}
bool AlignmentOverlay::Placement::operator!=(const Placement &other) const {
    return std::tie(x, y, horizontal, vertical, scale) !=
           std::tie(other.x, other.y, other.horizontal, other.vertical, other.scale);
}
double AlignmentOverlay::interpolate(double a, double b, double t) {
    return a + (b - a) * t;
}
AlignmentOverlay::Shape AlignmentOverlay::interpolate(Shape a, Shape b, double t) {
    return {interpolate(a.width, b.width, t), interpolate(a.height, b.height, t),
            interpolate(a.radius, b.radius, t)};
}
AlignmentOverlay::Placement AlignmentOverlay::interpolate(Placement a, Placement b, double t) {
    return {interpolate(a.x, b.x, t), interpolate(a.y, b.y, t),
            interpolate(a.horizontal, b.horizontal, t), interpolate(a.vertical, b.vertical, t),
            interpolate(a.scale, b.scale, t)};
}
AlignmentOverlay::AlignmentOverlay(vr::IVROverlay *overlay, const PopupSettings &settings,
                                   cairo_surface_t *icon, vr::IVRSystem *system)
    : api(overlay), popup(settings), artwork(icon), panel(api), view(visible_bounds(system)) {}

void AlignmentOverlay::hide() {
    active = false;
}

void AlignmentOverlay::accept(const Feedback &next) {
    if (next.active) {
        if (original_message != next.message) {
            original_message = next.message;
            message = ButtonGlyphs::chords(original_message);
            dirty = true;
        }
        dirty |= state != next.state || progress != next.progress;
        state = next.state;
        timestamp = next.time;
        progress = next.progress;
    }
    active = next.active;
}

std::string_view AlignmentOverlay::instruction() const {
    return active && (state == "palm" || state == "realign" || state == "restart")
               ? std::string_view(message)
               : std::string_view{};
}

bool AlignmentOverlay::visible(double now) const {
    return popup.size != ct::ui::PopupSize::Off && active && now - timestamp >= -.02 &&
           now - timestamp <= .5;
}

AlignmentOverlay::Card AlignmentOverlay::selected_card() const {
    if (popup.size == ct::ui::PopupSize::Large)
        return Card::Large;
    if (popup.size == ct::ui::PopupSize::Medium)
        return Card::Medium;
    if (state == "error")
        return Card::Error;
    if (state == "palm" || state == "realign" || state == "restart")
        return Card::Guide;
    return Card::Pill;
}

AlignmentOverlay::Shape AlignmentOverlay::dimensions(Card selected) {
    constexpr std::array<Shape, 5> sizes{{
        {312, 92, 46},
        {786, 148, 28},
        {738, 148, 28},
        {930, 212, 20},
        {width, height, 20},
    }};
    if (size_t(selected) >= sizes.size())
        throw std::logic_error("invalid tracking popup card");
    return sizes[size_t(selected)];
}

AlignmentOverlay::ViewBounds AlignmentOverlay::visible_bounds(vr::IVRSystem *system) {
    ViewBounds result;
    if (!system)
        return result;
    for (const auto eye : {vr::Eye_Left, vr::Eye_Right}) {
        float left = 0, right = 0, top = 0, bottom = 0;
        system->GetProjectionRaw(eye, &left, &right, &top, &bottom);
        const auto eye_pose = system->GetEyeToHeadTransform(eye);
        const double x = eye_pose.m[0][3], y = eye_pose.m[1][3];
        const double distance = depth + eye_pose.m[2][3];
        if (!(left < 0 && right > 0 && top < 0 && bottom > 0 && distance > 0) ||
            !std::isfinite(left + right + top + bottom + x + y + distance))
            return {};
        // Intersect the two eye views and keep the artwork away from their edges.
        constexpr double inset = .82;
        result.half_width = std::min(
            {result.half_width, -x - left * distance * inset, x + right * distance * inset});
        result.top = std::min(result.top, y - top * distance * inset);
        result.bottom = std::max(result.bottom, y - bottom * distance * inset);
    }
    if (result.half_width <= 0 || result.top <= result.bottom)
        return {};
    return result;
}

AlignmentOverlay::Placement AlignmentOverlay::anchor(ct::ui::PopupPosition position,
                                                     ct::ui::PopupSize size, ViewBounds view) {
    if (position == ct::ui::PopupPosition::Center)
        return {0, -.24, .5, .5, 1};
    using ct::ui::PopupSize;
    const bool minimal = size == PopupSize::Minimal;
    // Reserve room for Minimal's widest state so the outer edge stays fixed as it opens.
    const auto envelope = dimensions(minimal                     ? Card::Guide
                                     : size == PopupSize::Medium ? Card::Medium
                                                                 : Card::Large);
    const double half_width = envelope.width * meters / (2 * width);
    const double half_height = envelope.height * meters / (2 * width);
    const double side_gap = std::min(.035, view.half_width * .2);
    const double scale = std::min({1., (view.half_width - side_gap) / half_width,
                                   (view.top - view.bottom) / (2 * half_height)});
    const double edge = std::min(view.half_width, minimal ? .29 : half_width + .078);
    const double middle = (view.top + view.bottom) / 2;
    const double room = std::max(0., (view.top - view.bottom) / 2 - half_height * scale);
    const double y = std::clamp(.055, middle - room, middle + room);
    const double side = position == ct::ui::PopupPosition::Left ? -1 : 1;
    return {side * (edge - meters * scale / 2), y, (side + 1) / 2, .5, scale};
}

std::optional<AlignmentOverlay::Frame> AlignmentOverlay::update(bool awake, double now) {
    if (!awake || popup.size == ct::ui::PopupSize::Off) {
        opacity.snap(0);
        presenting = false;
        return {};
    }
    const bool show = visible(now);
    if (show) {
        const auto next = selected_card();
        const auto position = anchor(popup.position, popup.size, view);
        if (!presenting) {
            card = previous_card = next == Card::Error ? Card::Pill : next;
            shape.snap(dimensions(card));
            placement.snap(position);
            presenting = true;
        }
        if (card != next) {
            previous_card = card;
            card = next;
        }
        shape.retarget(dimensions(card), now, .24);
        placement.retarget(position, now, .24);
        opacity.retarget(1, now, .15);
    } else
        opacity.retarget(0, now, .18);
    const auto alpha = opacity.at(now);
    if (alpha == 0) {
        if (!show)
            presenting = false;
        return {};
    }
    const double blend = std::clamp((now - shape.start) / .24, 0., 1.);
    return Frame{shape.at(now), placement.at(now), alpha, blend};
}

bool AlignmentOverlay::spinning() const {
    return progress < 0 && state != "error" && state != "ready";
}

const char *AlignmentOverlay::title() const {
    constexpr std::pair<std::string_view, const char *> labels[]{
        {"ready", "Gamepad ready"},           {"error", "Gamepad tracking needs attention"},
        {"connecting", "Connecting gamepad"}, {"palm", "Finding your gamepad"},
        {"realign", "Set gamepad heading"},   {"restart", "Keep holding to restart"},
    };
    for (const auto &[phase, title] : labels)
        if (state == phase)
            return title;
    return "Aligning your gamepad";
}

void AlignmentOverlay::paint_text(cairo_t *c, Card selected, uint32_t accent) const {
    if (selected == Card::Pill) {
        const auto label = state == "connecting" ? "Connecting"
                           : state == "error"    ? "Tracking paused"
                           : state == "ready"    ? "Gamepad ready"
                                                 : "Aligning";
        canvas.centered(c, 94, 0, 204, 92, label, 24, Palette::text, true);
        return;
    }
    if (selected == Card::Error) {
        canvas.text(c, 126, 46, "Tracking paused", 28, accent);
        canvas.text(c, 126, 85, "Keep the gamepad connected.", 23);
        canvas.text(c, 126, 120, "Open the Tracking tab in Controller Utils.", 23,
                    Palette::secondary);
        return;
    }
    if (selected == Card::Guide) {
        canvas.text(c, 126, 52, title(), 28);
        canvas.wrapped(c, 126, 91, message, 634, 2, 23, Palette::secondary);
        return;
    }
    constexpr struct {
        int x, caption_y, title_y, body_y, body_width, caption_size, title_size, body_size, step_y,
            step_pitch;
    } layouts[] = {{158, 34, 73, 111, 746, 17, 30, 22, 184, 188},
                   {184, 39, 84, 126, 875, 18, 32, 23, 210, 220}};
    const auto &layout = layouts[selected == Card::Large];
    canvas.text(c, layout.x, layout.caption_y, "STEAM CONTROLLER", layout.caption_size,
                Palette::muted);
    canvas.text(c, layout.x, layout.title_y, title(), layout.title_size);
    canvas.wrapped(c, layout.x, layout.body_y, message, layout.body_width, 2, layout.body_size,
                   Palette::secondary);
    const int step = state == "ready" ? 4 : state == "palm" ? 2 : 0;
    const char *labels[] = {"Connect", "Motion", "Palm + LED", "Aligned"};
    for (int i = 0; i < 4; ++i) {
        const double left = layout.x + 6 + i * layout.step_pitch, y = layout.step_y;
        Canvas::color(c, i < step ? accent : Palette::control);
        cairo_arc(c, left, y, 4, 0, 6.283185307);
        cairo_fill(c);
        canvas.text(c, left + 14, y + 7, labels[i], layout.caption_size,
                    i < step ? Palette::text : Palette::muted);
    }
}

namespace {
constexpr double circle = 6.283185307, spinner_speed = 2.1, spinner_span = circle * .64;

struct Spinner {
    double x, y, ring;
    explicit Spinner(double h)
        : x(43 + (h - 92) * 40 / 148), y(h / 2 - (h - 92) * 9 / 148),
          ring(27 + (h - 92) * 38 / 148) {}
};
} // namespace

Rect AlignmentOverlay::spinner_bounds(const Frame &frame, double before, double now) const {
    const Spinner spinner(frame.shape.height);
    const double cx = frame.x() + spinner.x, cy = frame.y() + spinner.y;
    const double radius = spinner.ring + 4;
    // The arc changes where its two ends sweep. Bound both sweeps and the stroke fringe.
    const double middle = std::fmod((before + now) / 2 * spinner_speed, circle);
    const double margin = 4 + spinner.ring * (now - before) * spinner_speed / 2;
    const auto span = [&](double center, double (*axis)(double), int limit) {
        const double a = center + spinner.ring * axis(middle);
        const double b = center + spinner.ring * axis(middle + spinner_span);
        return std::pair{
            std::max(0, int(std::floor(std::max(center - radius, std::min(a, b) - margin)))),
            std::min(limit, int(std::ceil(std::min(center + radius, std::max(a, b) + margin))))};
    };
    const auto [left, right] = span(cx, std::cos, width);
    const auto [top, bottom] = span(cy, std::sin, height);
    return {left, top, right - left, bottom - top};
}

void AlignmentOverlay::paint(cairo_t *c, const Frame &frame, double now,
                             std::optional<Rect> dirty_rect) const {
    cairo_save(c);
    if (dirty_rect) {
        const auto [x, y, w, h] = *dirty_rect;
        cairo_rectangle(c, x, y, w, h);
        cairo_clip(c);
    }
    cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);
    cairo_translate(c, frame.x(), frame.y());
    const auto [w, h, radius] = frame.shape;
    Canvas::rounded_path(c, 0, 0, w, h, radius);
    cairo_clip(c);
    Canvas::color(c, Palette::background);
    cairo_paint(c);
    const uint32_t accent = state == "ready"   ? Palette::ready
                            : state == "error" ? Palette::warning
                                               : Palette::accent;
    const auto expanded = [](Card value) { return value == Card::Medium || value == Card::Large; };
    if (!dirty_rect && (expanded(card) || expanded(previous_card))) {
        const auto line = expanded(card) == expanded(previous_card)
                              ? 1.
                              : (expanded(card) ? frame.blend : 1 - frame.blend);
        Canvas::rectangle(c, 0, 0, w, 4 * line, accent);
    }

    // The icon and ring stay present throughout the reveal. Text crossfades at fixed widths.
    const auto [cx, cy, ring] = Spinner(h);
    const double icon = 40 + (h - 92) * 58 / 148;
    Canvas::draw_icon(c, artwork, cx - icon / 2, cy - icon / 2, icon);
    Canvas::color(c, Palette::control);
    cairo_set_line_width(c, 3.5 + (h - 92) * 1.5 / 148);
    cairo_arc(c, cx, cy, ring, 0, circle);
    cairo_stroke(c);
    Canvas::color(c, accent);
    const bool spin = spinning();
    const double start = spin ? std::fmod(now * spinner_speed, circle) : -circle / 4;
    const double amount = spin ? spinner_span : circle * (progress < 0 ? 1 : progress);
    if (amount > 0) {
        cairo_save(c);
        if (amount < circle) {
            cairo_move_to(c, cx, cy);
            cairo_arc(c, cx, cy, ring + 8, start, start + amount);
            cairo_close_path(c);
            cairo_clip(c);
        }
        cairo_arc(c, cx, cy, ring, 0, circle);
        cairo_stroke(c);
        cairo_restore(c);
    }

    if (!dirty_rect && (previous_card == card || frame.blend >= 1))
        paint_text(c, card, accent);
    else if (!dirty_rect) {
        const auto fade = [&](Card style, double alpha) {
            if (alpha <= 0)
                return;
            cairo_push_group(c);
            paint_text(c, style, accent);
            cairo_pop_group_to_source(c);
            cairo_paint_with_alpha(c, alpha);
        };
        fade(previous_card, std::max(0., 1 - frame.blend / .55));
        fade(card, std::clamp((frame.blend - .45) / .55, 0., 1.));
    }
    cairo_restore(c);
}

void AlignmentOverlay::render(bool awake, double now) {
    const auto frame = update(awake, now);
    if (!frame) {
        if (shown)
            check(api->HideOverlay(panel), "gamepad progress hide");
        shown = false;
        return;
    }
    if (!panel) {
        check(api->CreateOverlay("controllerutils.progress", "Gamepad tracking progress",
                                 panel.out()),
              "gamepad progress panel");
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_VisibleInDashboard, true),
              "progress visibility");
        // Cairo's ARGB32 pixels already contain premultiplied alpha.
        check(api->SetOverlayFlag(panel, vr::VROverlayFlags_IsPremultiplied, true),
              "progress alpha composition");
        check(api->SetOverlaySortOrder(panel, 101), "progress order");
        const vr::VRTextureBounds_t bounds{0, 1, 1, 0};
        check(api->SetOverlayTextureBounds(panel, &bounds), "progress texture bounds");
    }
    const bool moving = !painted || painted->shape != frame->shape ||
                        painted->placement != frame->placement || painted->blend != frame->blend;
    if (!shown || dirty || ((moving || spinning()) && now - last_paint >= .032)) {
        if (!painted || painted->placement.scale != frame->placement.scale)
            check(api->SetOverlayWidthInMeters(panel, meters * float(frame->placement.scale)),
                  "progress size");
        if (!painted || painted->placement != frame->placement) {
            const auto transform = frame->transform();
            check(api->SetOverlayTransformTrackedDeviceRelative(panel, 0, &transform),
                  "progress position");
        }
        std::optional<Rect> dirty_rect;
        if (shown && !moving && !dirty && spinning())
            dirty_rect = spinner_bounds(*frame, last_paint, now);
        paint(canvas.begin(width, height), *frame, now, dirty_rect);
        canvas.upload(api, panel, dirty_rect);
        dirty = false;
        last_paint = now;
        painted = frame;
    }
    if (last_opacity != frame->opacity) {
        check(api->SetOverlayAlpha(panel, float(frame->opacity)), "progress opacity");
        last_opacity = frame->opacity;
    }
    if (!shown)
        check(api->ShowOverlay(panel), "gamepad progress show");
    shown = true;
}

} // namespace ct::ui
