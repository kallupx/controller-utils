#pragma once
#include "canvas.h"
#include "messages.h"
#include <algorithm>

namespace ct::ui {
struct AlignmentOverlay {
    // The transparent canvas keeps the compositor quad at its familiar physical size.
    static constexpr int width = 1100, height = 240;
    static constexpr float meters = .65f, depth = .85f;
    enum class Card { Pill, Guide, Error, Medium, Large };
    struct Shape {
        double width = 0, height = 0, radius = 0;
        bool operator!=(const Shape &other) const;
        bool operator==(const Shape &other) const {
            return !(*this != other);
        }
    };
    struct Placement {
        double x = 0, y = 0, horizontal = 0, vertical = 0, scale = 0;
        bool operator!=(const Placement &other) const;
        bool operator==(const Placement &other) const {
            return !(*this != other);
        }
    };
    struct ViewBounds {
        double half_width = .42, bottom = -.20, top = .20;
    };

    static Shape interpolate(Shape a, Shape b, double t);
    static Placement interpolate(Placement a, Placement b, double t);
    static double interpolate(double a, double b, double t);

    template <class T> struct Transition {
        T from{}, target{};
        double start = 0, duration = 0;

        T at(double now) const {
            if (duration == 0 || now >= start + duration)
                return target;
            const double t = std::clamp((now - start) / duration, 0., 1.);
            return interpolate(from, target, t * t * (3 - 2 * t));
        }
        void retarget(T next, double now, double seconds) {
            if (next != target) {
                from = at(now);
                target = next;
                start = now;
                duration = seconds;
            }
        }
        void snap(T next) {
            from = target = next;
            duration = 0;
        }
    };

    struct Frame {
        Shape shape;
        Placement placement;
        double opacity, blend;
        double x() const {
            return (width - shape.width) * placement.horizontal;
        }
        double y() const {
            return (height - shape.height) * placement.vertical;
        }
        vr::HmdMatrix34_t transform() const {
            return {
                {{1, 0, 0, float(placement.x)}, {0, 1, 0, float(placement.y)}, {0, 0, 1, -depth}}};
        }
    };

    vr::IVROverlay *api;
    const PopupSettings &popup;
    cairo_surface_t *artwork;
    Canvas canvas;
    OverlayHandle panel;
    bool active = false, dirty = true, presenting = false, shown = false;
    double timestamp = 0, progress = -1, last_paint = 0, last_opacity = -1;
    std::string state, message, original_message;
    Card card = Card::Pill, previous_card = Card::Pill;
    Transition<Shape> shape;
    Transition<Placement> placement;
    Transition<double> opacity;
    std::optional<Frame> painted;
    ViewBounds view;

    explicit AlignmentOverlay(vr::IVROverlay *overlay, const PopupSettings &settings,
                              cairo_surface_t *icon, vr::IVRSystem *system = nullptr);

    void hide();
    void accept(const Feedback &next);
    std::string_view instruction() const;
    bool visible(double now) const;
    Card selected_card() const;
    static Shape dimensions(Card selected);
    static ViewBounds visible_bounds(vr::IVRSystem *system);
    static Placement anchor(ct::ui::PopupPosition position, ct::ui::PopupSize size,
                            ViewBounds view);
    std::optional<Frame> update(bool awake, double now);
    bool spinning() const;
    const char *title() const;
    void paint_text(cairo_t *c, Card selected, uint32_t accent) const;
    Rect spinner_bounds(const Frame &frame, double before, double now) const;
    void paint(cairo_t *c, const Frame &frame, double now,
               std::optional<Rect> dirty_rect = {}) const;
    void render(bool awake, double now);
};
} // namespace ct::ui
