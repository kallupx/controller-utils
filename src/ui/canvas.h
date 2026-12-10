#pragma once
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include "button_glyphs.h"
#include <GL/gl.h>
#include <openvr.h>
#include <filesystem>

namespace ct::ui {
using CairoSurface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;

struct Rect {
    int x, y, width, height;
};

class OverlayHandle {
    vr::IVROverlay *api_;
    vr::VROverlayHandle_t value_ = 0;

  public:
    explicit OverlayHandle(vr::IVROverlay *api) : api_(api) {}
    OverlayHandle(const OverlayHandle &) = delete;
    OverlayHandle &operator=(const OverlayHandle &) = delete;
    ~OverlayHandle();
    operator vr::VROverlayHandle_t() const {
        return value_;
    }
    vr::VROverlayHandle_t *out() {
        return &value_;
    }
};

class GlTexture {
    GLuint texture_ = 0;

  public:
    GlTexture() = default;
    GlTexture(const GlTexture &) = delete;
    GlTexture &operator=(const GlTexture &) = delete;
    ~GlTexture();
    void upload(vr::IVROverlay *api, vr::VROverlayHandle_t handle, cairo_surface_t *image,
                std::optional<Rect> dirty = {});
};

class Canvas {
    CairoSurface image_{nullptr, cairo_surface_destroy};
    std::unique_ptr<cairo_t, decltype(&cairo_destroy)> context_{nullptr, cairo_destroy};
    GlTexture texture_;

    struct Lines {
        std::array<std::string_view, 3> text;
        int count = 0;
        bool ellipsis = false;
    };
    Lines wrap(cairo_t *c, std::string_view value, double limit, int lines, double size,
               uint32_t ink) const;
    void paint_lines(cairo_t *c, double x, double y, const Lines &lines, double limit, double size,
                     uint32_t ink, double leading) const;

  public:
    mutable ButtonGlyphs glyphs;
    cairo_t *begin(int width, int height);
    void upload(vr::IVROverlay *api, vr::VROverlayHandle_t handle, std::optional<Rect> dirty = {});
    static CairoSurface artwork(const std::filesystem::path &root);
    static void draw_icon(cairo_t *c, cairo_surface_t *artwork, double x, double y, double size);
    static void color(cairo_t *c, uint32_t value);
    static void rectangle(cairo_t *c, double x, double y, double w, double h, uint32_t value);
    static void chevron(cairo_t *c, double x, double y, double half_width, double rise, double dip,
                        int direction, uint32_t ink);
    static void rounded_path(cairo_t *c, double x, double y, double w, double h, double radius);
    void text(cairo_t *c, double x, double y, std::string_view value, double size = 26,
              uint32_t ink = Palette::text) const;
    void centered(cairo_t *c, double x, double y, double w, double h, std::string_view value,
                  double size, uint32_t ink = Palette::text, bool left = false) const;
    void wrapped(cairo_t *c, double x, double y, std::string_view value, double limit, int lines,
                 double size, uint32_t ink, double leading = 9) const;
    void pair(cairo_t *c, double x, double y, double w, double h, std::string_view title,
              std::string_view description, double title_size = 27, double description_size = 20,
              uint32_t title_ink = Palette::text, uint32_t description_ink = Palette::muted,
              double gap = 10, int description_lines = 2, double leading = 9) const;
};
} // namespace ct::ui
