#include "canvas.h"
#include "vr.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ct::ui {
OverlayHandle::~OverlayHandle() {
    if (value_) {
        api_->HideOverlay(value_);
        api_->ClearOverlayTexture(value_);
        api_->DestroyOverlay(value_);
    }
}

GlTexture::~GlTexture() {
    if (texture_)
        glDeleteTextures(1, &texture_);
}

void GlTexture::upload(vr::IVROverlay *api, vr::VROverlayHandle_t handle, cairo_surface_t *image,
                       std::optional<Rect> dirty) {
    cairo_surface_flush(image);
    const int width = cairo_image_surface_get_width(image);
    const int height = cairo_image_surface_get_height(image);
    const auto pixels = cairo_image_surface_get_data(image);
    glActiveTexture(GL_TEXTURE0);
    const bool allocate = !texture_;
    if (allocate)
        glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    if (allocate) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_BYTE,
                     pixels);
    } else {
        const auto [x, y, w, h] = dirty.value_or(Rect{0, 0, width, height});
        const int stride = cairo_image_surface_get_stride(image);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_BGRA, GL_UNSIGNED_BYTE,
                        pixels + y * stride + x * 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    glFlush();
    if (glGetError() != GL_NO_ERROR)
        throw std::runtime_error("Cairo overlay GPU upload failed");
    const vr::Texture_t value{reinterpret_cast<void *>(uintptr_t(texture_)), vr::TextureType_OpenGL,
                              vr::ColorSpace_Auto};
    check(api->SetOverlayTexture(handle, &value), "Cairo overlay GPU texture");
}

cairo_t *Canvas::begin(int width, int height) {
    if (!image_) {
        image_.reset(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
        context_.reset(cairo_create(image_.get()));
        if (cairo_status(context_.get()) != CAIRO_STATUS_SUCCESS)
            throw std::runtime_error("cannot create Cairo overlay canvas");
        cairo_select_font_face(context_.get(), "Motiva Sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
    }
    return context_.get();
}
void Canvas::upload(vr::IVROverlay *api, vr::VROverlayHandle_t handle, std::optional<Rect> dirty) {
    texture_.upload(api, handle, image_.get(), dirty);
}

CairoSurface Canvas::artwork(const std::filesystem::path &root) {
    CairoSurface image(
        cairo_image_surface_create_from_png((root / "assets/controller-icon.png").c_str()),
        cairo_surface_destroy);
    if (cairo_surface_status(image.get()) != CAIRO_STATUS_SUCCESS)
        throw std::runtime_error("Controller Utils icon is missing or invalid");
    return image;
}
void Canvas::color(cairo_t *c, uint32_t value) {
    cairo_set_source_rgb(c, ((value >> 16) & 255) / 255., ((value >> 8) & 255) / 255.,
                         (value & 255) / 255.);
}
void Canvas::rectangle(cairo_t *c, double x, double y, double w, double h, uint32_t value) {
    color(c, value);
    cairo_rectangle(c, x, y, w, h);
    cairo_fill(c);
}
void Canvas::chevron(cairo_t *c, double x, double y, double half_width, double rise, double dip,
                     int direction, uint32_t ink) {
    color(c, ink);
    cairo_set_line_width(c, 2.5);
    cairo_move_to(c, x - half_width, y - rise * direction);
    cairo_line_to(c, x, y + dip * direction);
    cairo_line_to(c, x + half_width, y - rise * direction);
    cairo_stroke(c);
}
void Canvas::rounded_path(cairo_t *c, double x, double y, double w, double h, double radius) {
    constexpr double quarter = 1.5707963267948966;
    cairo_new_sub_path(c);
    cairo_arc(c, x + w - radius, y + radius, radius, -quarter, 0);
    cairo_arc(c, x + w - radius, y + h - radius, radius, 0, quarter);
    cairo_arc(c, x + radius, y + h - radius, radius, quarter, 2 * quarter);
    cairo_arc(c, x + radius, y + radius, radius, 2 * quarter, 3 * quarter);
    cairo_close_path(c);
}
void Canvas::draw_icon(cairo_t *c, cairo_surface_t *artwork, double x, double y, double size) {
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

void Canvas::text(cairo_t *c, double x, double y, std::string_view value, double size,
                  uint32_t ink) const {
    color(c, ink);
    glyphs.layout(c, value, size, true, x, y, ink);
}
void Canvas::centered(cairo_t *c, double x, double y, double w, double h, std::string_view value,
                      double size, uint32_t ink, bool left) const {
    color(c, ink);
    glyphs.layout(c, value, size, true, 0, 0, ink, LabelBox{x, y, w, h, left});
}
Canvas::Lines Canvas::wrap(cairo_t *c, std::string_view value, double limit, int lines, double size,
                           uint32_t ink) const {
    Lines result{};
    lines = std::clamp(lines, 1, int(result.text.size()));
    if (value.empty())
        return result;
    const auto space = glyphs.layout(c, " ", size).x_advance;
    double width = 0;
    size_t line = 0;
    for (size_t start = 0; start < value.size();) {
        auto end = value.find(' ', start);
        if (end == value.npos)
            end = value.size();
        const auto word = value.substr(start, end - start);
        const auto advance = glyphs.layout(c, word, size, false, 0, 0, ink).x_advance;
        if (start != line && width + space + advance > limit) {
            result.text[result.count++] = value.substr(line, start - line - 1);
            if (result.count == lines) {
                result.ellipsis = true;
                return result;
            }
            line = start;
            width = 0;
        }
        width += (start == line ? 0 : space) + advance;
        start = end + 1;
    }
    result.text[result.count++] = value.substr(line);
    return result;
}
void Canvas::paint_lines(cairo_t *c, double x, double y, const Lines &lines, double limit,
                         double size, uint32_t ink, double leading) const {
    if (!lines.count)
        return;
    color(c, ink);
    cairo_save(c);
    cairo_rectangle(c, x, y - size - 2, limit, (lines.count - 1) * (size + leading) + size + 12);
    cairo_clip(c);
    for (int i = 0; i < lines.count; ++i) {
        const auto bounds = glyphs.layout(c, lines.text[i], size, true, x, y, ink);
        if (lines.ellipsis && i + 1 == lines.count)
            text(c, x + bounds.x_advance, y, "...", size, ink);
        y += size + leading;
    }
    cairo_restore(c);
}
void Canvas::wrapped(cairo_t *c, double x, double y, std::string_view value, double limit,
                     int lines, double size, uint32_t ink, double leading) const {
    const auto wrapped = wrap(c, value, limit, lines, size, ink);
    paint_lines(c, x, y, wrapped, limit, size, ink, leading);
}
void Canvas::pair(cairo_t *c, double x, double y, double w, double h, std::string_view title,
                  std::string_view description, double title_size, double description_size,
                  uint32_t title_ink, uint32_t description_ink, double gap, int description_lines,
                  double leading) const {
    const auto heading = glyphs.layout(c, title, title_size, false, 0, 0, title_ink);
    const auto lines =
        wrap(c, description, w, description_lines, description_size, description_ink);
    double y_detail = 0, bottom = heading.y_bearing + heading.height;
    if (lines.count) {
        const auto first =
            glyphs.layout(c, lines.text.front(), description_size, false, 0, 0, description_ink);
        const auto last = glyphs.layout(c, lines.text[lines.count - 1], description_size, false, 0,
                                        0, description_ink);
        y_detail = bottom + gap - first.y_bearing;
        bottom = y_detail + (lines.count - 1) * (description_size + leading) + last.y_bearing +
                 last.height;
    }
    const double baseline =
        std::round(y + (h - std::ceil(bottom) - std::floor(heading.y_bearing)) / 2);
    cairo_save(c);
    cairo_rectangle(c, x, y, w, h);
    cairo_clip(c);
    text(c, x - std::min(0., heading.x_bearing), baseline, title, title_size, title_ink);
    paint_lines(c, x, baseline + y_detail, lines, w, description_size, description_ink, leading);
    cairo_restore(c);
}
} // namespace ct::ui
