#pragma once
#include <cairo/cairo.h>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ct::ui {
struct Palette {
    static constexpr uint32_t background = 0x0e141b, sidebar = 0x1b2029, card = 0x23262e,
                              control = 0x3d4450, open = 0x516071, disabled = 0x67707b,
                              muted = 0x8b929a, secondary = 0xb8bcbf, text = 0xdcdedf,
                              white = 0xffffff, accent = 0x1a9fff, warning = 0xe9b04c,
                              ready = 0x59bf40;
};
struct LabelBox {
    double x, y, width, height;
    bool left;
};

class ButtonGlyphs {
    struct Glyph {
        std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> image{
            nullptr, cairo_surface_destroy};
        bool loaded = false;
        int x = 0, y = 0, width = 0, height = 0;
    };
    struct Run {
        std::string_view text;
        const Glyph *glyph;
        double x;
    };
    std::array<std::array<Glyph, 2>, 28> cache_;
    std::vector<Run> runs_;
    std::string text_;
    const Glyph *load(size_t index, bool dark);

  public:
    static std::string binding(std::string_view label);
    static std::string chords(std::string value);
    cairo_text_extents_t layout(cairo_t *c, std::string_view value, double size, bool draw = false,
                                double x = 0, double y = 0, uint32_t ink = Palette::text,
                                std::optional<LabelBox> box = {});
};
} // namespace ct::ui
