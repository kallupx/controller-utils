#pragma once

struct AlignmentOverlay {
    // The transparent canvas keeps the compositor quad at its familiar physical size.
    static constexpr int width = 1100, height = 240;
    static constexpr float meters = .65f, depth = .85f;
    enum class Card { Pill, Guide, Error, Medium, Large };
    using Shape = std::array<double, 3>;     // width, height, and corner radius in pixels
    using Placement = std::array<double, 5>; // head-relative x and y, canvas alignment, scale
    struct ViewBounds {
        double half_width = .42, bottom = -.20, top = .20;
    };

    template <size_t N> struct Transition {
        std::array<double, N> from{}, target{};
        double start = 0, duration = 0;

        std::array<double, N> at(double now) const {
            if (duration == 0 || now >= start + duration)
                return target;
            const double t = std::clamp((now - start) / duration, 0., 1.);
            const double eased = t * t * (3 - 2 * t);
            auto result = from;
            for (size_t i = 0; i < N; ++i)
                result[i] += (target[i] - from[i]) * eased;
            return result;
        }
        void retarget(std::array<double, N> next, double now, double seconds) {
            if (next != target) {
                from = at(now);
                target = next;
                start = now;
                duration = seconds;
            }
        }
        void snap(std::array<double, N> next) {
            from = target = next;
            duration = 0;
        }
    };

    struct Frame {
        Shape shape;
        Placement placement;
        double opacity, blend;
        double x() const {
            return (width - shape[0]) * placement[2];
        }
        double y() const {
            return (height - shape[1]) * placement[3];
        }
        vr::HmdMatrix34_t transform() const {
            return {{{1, 0, 0, float(placement[0])},
                     {0, 1, 0, float(placement[1])},
                     {0, 0, 1, -depth}}};
        }
    };

    Dashboard &dashboard;
    vr::IVROverlay *api;
    vr::VROverlayHandle_t panel = 0;
    GLuint texture = 0;
    bool active = false, dirty = true, presenting = false, shown = false;
    double timestamp = 0, progress = -1, last_paint = 0, last_opacity = -1;
    std::string state, message;
    Card card = Card::Pill, previous_card = Card::Pill;
    Transition<3> shape;
    Transition<5> placement;
    Transition<1> opacity;
    std::optional<Frame> painted;
    ViewBounds view;

    explicit AlignmentOverlay(Dashboard &owner, vr::IVRSystem *system = nullptr)
        : dashboard(owner), api(owner.api), view(visible_bounds(system)) {}
    ~AlignmentOverlay() {
        if (panel) {
            api->HideOverlay(panel);
            api->ClearOverlayTexture(panel);
            api->DestroyOverlay(panel);
        }
        glDeleteTextures(1, &texture);
    }
    void hide() {
        active = false;
        dashboard.tracking_feedback({});
    }
    bool accept(const ct::ui::Command &command) {
        const auto next = std::get_if<ct::ui::Feedback>(&command);
        if (!next)
            return false;
        dashboard.tracking_feedback(*next);
        if (next->active) {
            const auto instruction = ButtonGlyphs::chords(next->message);
            dirty |= state != next->state || message != instruction || progress != next->progress;
            state = next->state;
            message = instruction;
            timestamp = next->time;
            progress = next->progress;
        }
        active = next->active;
        return true;
    }
    bool visible(double now) const {
        return dashboard.popup.size != ct::ui::PopupSize::Off && active &&
               now - timestamp >= -.02 && now - timestamp <= .5;
    }
    Card selected_card() const {
        if (dashboard.popup.size == ct::ui::PopupSize::Large)
            return Card::Large;
        if (dashboard.popup.size == ct::ui::PopupSize::Medium)
            return Card::Medium;
        if (state == "error")
            return Card::Error;
        if (state == "palm" || state == "realign" || state == "restart")
            return Card::Guide;
        return Card::Pill;
    }
    static Shape dimensions(Card selected) {
        switch (selected) {
        case Card::Pill:
            return {312, 92, 46};
        case Card::Guide:
            return {786, 148, 28};
        case Card::Error:
            return {738, 148, 28};
        case Card::Medium:
            return {930, 212, 20};
        case Card::Large:
            return {width, height, 20};
        }
        throw std::logic_error("invalid tracking popup card");
    }
    static ViewBounds visible_bounds(vr::IVRSystem *system) {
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
    static Placement anchor(ct::ui::PopupPosition position, ct::ui::PopupSize size,
                            ViewBounds view) {
        if (position == ct::ui::PopupPosition::Center)
            return {0, -.24, .5, .5, 1};
        using ct::ui::PopupSize;
        const bool minimal = size == PopupSize::Minimal;
        // Reserve room for Minimal's widest state so the outer edge stays fixed as it opens.
        const auto envelope = dimensions(minimal                     ? Card::Guide
                                         : size == PopupSize::Medium ? Card::Medium
                                                                     : Card::Large);
        const double half_width = envelope[0] * meters / (2 * width);
        const double half_height = envelope[1] * meters / (2 * width);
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
    std::optional<Frame> update(bool awake, double now) {
        if (!awake || dashboard.popup.size == ct::ui::PopupSize::Off) {
            opacity.snap({0});
            presenting = false;
            return {};
        }
        const bool show = visible(now);
        if (show) {
            const auto next = selected_card();
            const auto position = anchor(dashboard.popup.position, dashboard.popup.size, view);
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
            opacity.retarget({1}, now, .15);
        } else
            opacity.retarget({0}, now, .18);
        const auto alpha = opacity.at(now)[0];
        if (alpha == 0) {
            if (!show)
                presenting = false;
            return {};
        }
        const double blend = std::clamp((now - shape.start) / .24, 0., 1.);
        return Frame{shape.at(now), placement.at(now), alpha, blend};
    }
    bool spinning() const {
        return progress < 0 && state != "error" && state != "ready";
    }
    const char *title() const {
        if (state == "ready")
            return "Gamepad ready";
        if (state == "error")
            return "Gamepad tracking needs attention";
        if (state == "connecting")
            return "Connecting gamepad";
        if (state == "palm")
            return "Finding your gamepad";
        if (state == "realign")
            return "Set gamepad heading";
        if (state == "restart")
            return "Keep holding to restart";
        return "Aligning your gamepad";
    }
    void paint_text(cairo_t *c, Card selected, uint32_t accent) const {
        if (selected == Card::Pill) {
            const auto label = state == "connecting" ? "Connecting"
                               : state == "error"    ? "Tracking paused"
                               : state == "ready"    ? "Gamepad ready"
                                                     : "Aligning";
            Dashboard::centered(c, 94, 0, 204, 92, label, 24, 0xdcdedf, true);
            return;
        }
        if (selected == Card::Error) {
            Dashboard::text(c, 126, 46, "Tracking paused", 28, accent);
            Dashboard::text(c, 126, 85, "Keep the gamepad connected.", 23);
            Dashboard::text(c, 126, 120, "Open the Tracking tab in Controller Utils.", 23,
                            0xb8bcbf);
            return;
        }
        if (selected == Card::Guide) {
            Dashboard::text(c, 126, 52, title(), 28);
            Dashboard::wrapped(c, 126, 91, message, 634, 2, 23, 0xb8bcbf);
            return;
        }
        const bool large = selected == Card::Large;
        const double x = large ? 184 : 158;
        Dashboard::text(c, x, large ? 39 : 34, "STEAM CONTROLLER", large ? 18 : 17, 0x8b929a);
        Dashboard::text(c, x, large ? 84 : 73, title(), large ? 32 : 30);
        Dashboard::wrapped(c, x, large ? 126 : 111, message, large ? 875 : 746, 2, large ? 23 : 22,
                           0xb8bcbf);
        const int step = state == "ready" ? 4 : state == "palm" ? 2 : 0;
        const char *labels[] = {"Connect", "Motion", "Palm + LED", "Aligned"};
        for (int i = 0; i < 4; ++i) {
            const double left = x + 6 + i * (large ? 220 : 188), y = large ? 210 : 184;
            Dashboard::color(c, i < step ? accent : 0x3d4450);
            cairo_arc(c, left, y, 4, 0, 6.283185307);
            cairo_fill(c);
            Dashboard::text(c, left + 14, y + 7, labels[i], large ? 18 : 17,
                            i < step ? 0xdcdedf : 0x8b929a);
        }
    }
    cairo_surface_t *paint(const Frame &frame, double now) const {
        auto image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        auto c = cairo_create(image);
        cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_translate(c, frame.x(), frame.y());
        const auto [w, h, radius] = frame.shape;
        Dashboard::rounded_path(c, 0, 0, w, h, radius);
        cairo_clip(c);
        Dashboard::color(c, 0x0e141b);
        cairo_paint(c);
        const uint32_t accent = state == "ready"   ? 0x59bf40
                                : state == "error" ? 0xe9b04c
                                                   : 0x1a9fff;
        const auto expanded = [](Card value) {
            return value == Card::Medium || value == Card::Large;
        };
        if (expanded(card) || expanded(previous_card)) {
            const auto line = expanded(card) == expanded(previous_card)
                                  ? 1.
                                  : (expanded(card) ? frame.blend : 1 - frame.blend);
            Dashboard::rectangle(c, 0, 0, w, 4 * line, accent);
        }

        // The icon and ring stay present throughout the reveal. Text crossfades at fixed widths.
        const double cx = 43 + (h - 92) * 40 / 148, cy = h / 2 - (h - 92) * 9 / 148;
        const double ring = 27 + (h - 92) * 38 / 148;
        const double icon = 40 + (h - 92) * 58 / 148;
        dashboard.draw_icon(c, cx - icon / 2, cy - icon / 2, icon);
        Dashboard::color(c, 0x3d4450);
        cairo_set_line_width(c, 3.5 + (h - 92) * 1.5 / 148);
        constexpr double circle = 6.283185307;
        cairo_arc(c, cx, cy, ring, 0, circle);
        cairo_stroke(c);
        Dashboard::color(c, accent);
        const double start = spinning() ? std::fmod(now * 2.1, circle) : -circle / 4;
        const double amount = spinning() ? circle * .64 : circle * (progress < 0 ? 1 : progress);
        cairo_arc(c, cx, cy, ring, start, start + amount);
        cairo_stroke(c);

        if (previous_card == card || frame.blend >= 1)
            paint_text(c, card, accent);
        else {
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
        cairo_destroy(c);
        return image;
    }
    void render(bool awake, double now) {
        const auto frame = update(awake, now);
        if (!frame) {
            if (shown)
                check(api->HideOverlay(panel), "gamepad progress hide");
            shown = false;
            return;
        }
        if (!panel) {
            check(
                api->CreateOverlay("controllerutils.progress", "Gamepad tracking progress", &panel),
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
                            painted->placement != frame->placement ||
                            painted->blend != frame->blend;
        if (!shown || dirty || ((moving || spinning()) && now - last_paint >= .032)) {
            if (!painted || painted->placement[4] != frame->placement[4])
                check(api->SetOverlayWidthInMeters(panel, meters * float(frame->placement[4])),
                      "progress size");
            if (!painted || painted->placement != frame->placement) {
                const auto transform = frame->transform();
                check(api->SetOverlayTransformTrackedDeviceRelative(panel, 0, &transform),
                      "progress position");
            }
            auto image = paint(*frame, now);
            dashboard.upload(texture, panel, image);
            cairo_surface_destroy(image);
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
};
