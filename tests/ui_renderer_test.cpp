#include "test_harness.h"
#include "fake_openvr.h"
#include "ui/renderer.h"
#include "platform/linux/resource.h"
#include "ui/model_renderer.h"
#include "ui/alignment.h"
#include "ui/dashboard.h"
#include "ui/pointer.h"
#include <cstring>
#include <cairo/cairo.h>
#include <fontconfig/fontconfig.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <thread>

namespace {
struct CoverageOverlay : ct_test::Overlay {
    using Overlay::Overlay;
    vr::VROverlayHandle_t body = 0, progress = 0;
    GLuint progress_texture = 0;
    bool keyboard_visible = false;
    bool covered = false;

    vr::EVROverlayError CreateOverlay(const char *key, const char *name,
                                      vr::VROverlayHandle_t *handle) override {
        const auto error = Overlay::CreateOverlay(key, name, handle);
        if (!error && std::string_view(key) == "controllerutils.body.0")
            body = *handle;
        if (!error && std::string_view(key) == "controllerutils.progress")
            progress = *handle;
        return error;
    }
    vr::EVROverlayError SetOverlayTexture(vr::VROverlayHandle_t handle,
                                          const vr::Texture_t *texture) override {
        using ct::ui::ModelRenderer;
        if (handle == body && !covered) {
            GLint previous = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
            glBindTexture(GL_TEXTURE_2D, GLuint(reinterpret_cast<uintptr_t>(texture->handle)));
            constexpr int size = ModelRenderer::Size;
            std::vector<uint8_t> pixels(2 * size * size * 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glBindTexture(GL_TEXTURE_2D, previous);
            assert(glGetError() == GL_NO_ERROR);
            std::array<size_t, 2> eyes{};
            for (size_t i = 0; i < pixels.size() / 4; ++i)
                eyes[i / size % 2] += pixels[i * 4 + 3] != 0;
            assert(eyes[0] > 1000 && eyes[1] > 1000);
            covered = true;
        }
        if (handle == progress)
            progress_texture = GLuint(reinterpret_cast<uintptr_t>(texture->handle));
        return Overlay::SetOverlayTexture(handle, texture);
    }
    bool IsOverlayVisible(vr::VROverlayHandle_t) override {
        return keyboard_visible;
    }
};
const bool cleanup_registered = [] {
    ct::test::cleanup = [] {
        cairo_debug_reset_static_data();
        FcFini();
    };
    return true;
}();
} // namespace
TEST(ui_renderer, behavior) {
    const auto root = std::filesystem::current_path();
    const ct_test::Library fake;
    const auto &library = fake.path;
    auto &state = fake.state();
    size_t before = 0;
    for (unsigned cycle = 0; cycle < 2; ++cycle) {
        state.reset();
        state.head_valid = true;
        {
            CoverageOverlay overlay(state);
            ct::Runtime runtime(true, library);
            runtime.overlay = &overlay;
            ct::ui::Presentation presentation;
            ct::ui::Renderer renderer(runtime, presentation, root);
            assert(state.initialized == 1);
            presentation.send(ct::ui::Operation::ShowSettings);
            const auto now = ct::raw_time();
            presentation.send(ct::ui::Controls{now,
                                               1 | 0x02200000,
                                               {.2f, .5f},
                                               {.1f, .2f},
                                               {-.2f, .3f},
                                               {-.4f, .3f, 0},
                                               {.5f, -.25f, 0}});
            presentation.send(ct::ui::KeyboardTyping{bool(cycle % 2)});
            presentation.send(ct::ui::Feedback{true, "realign", "View + Menu", now, .5});
            ct::ui::BodyPose pose;
            pose.optical_time = pose.orientation_time = pose.position_time = now;
            pose.model = {1, 0, 0, 0, 0, .8660254f, .5f, 0, 0, -.5f, .8660254f, 0, 0, 0, -.4f, 1};
            presentation.send(pose);
            std::atomic<bool> rendered{false};
            std::thread stop([&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (presentation.running() && std::chrono::steady_clock::now() < deadline) {
                    if (state.overlays_shown) {
                        rendered = true;
                        if (cycle % 2)
                            presentation.close();
                        else
                            presentation.send(ct::ui::Operation::Quit);
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                presentation.close();
            });
            std::exception_ptr failure;
            try {
                renderer.run();
            } catch (...) {
                failure = std::current_exception();
            }
            presentation.close();
            stop.join();
            if (failure)
                std::rethrow_exception(failure);
            assert(rendered && overlay.covered && state.textures_submitted >= 3 && !state.shutdown);
            assert(runtime.system && runtime.overlay);
        }
        assert(state.initialized == 1 && state.shutdown == 1 &&
               state.overlays_created == state.overlays_destroyed);
        if (!cycle)
            before = ct::test::fd_count();
        else
            assert(ct::test::fd_count() == before);
    }
    state.reset();
    {
        ct::Runtime runtime(true, library);
        ct::ui::Presentation presentation;
        state.overlay_failure = true;
        bool rejected = false;
        try {
            ct::ui::Renderer renderer(runtime, presentation, root);
        } catch (const std::exception &) {
            rejected = true;
        }
        state.overlay_failure = false;
        assert(rejected && state.overlays_created == state.overlays_destroyed && !state.shutdown);
    }
    state.head_valid = false;
    assert(state.shutdown == 1);
}

TEST(ui_renderer, defers_hidden_repaints_and_updates_spinner_texture) {
    using namespace ct::ui;
    ModelRenderer gpu;
    gpu.initialize({std::vector<Vertex>(3), {}});
    ct_test::State state;
    CoverageOverlay overlay(state);
    Dashboard dashboard(&overlay, [](Event) {});
    dashboard.initialize();
    dashboard.render(true, false);
    assert(dashboard.submitted && state.textures_submitted == 2);
    dashboard.dirty = true;
    dashboard.render(true, false);
    assert(dashboard.dirty && state.textures_submitted == 2);
    dashboard.accept(Operation::ShowSettings);
    dashboard.render(true, false);
    assert(!dashboard.dirty && !dashboard.show_requested && state.textures_submitted == 3);

    dashboard.popup.size = PopupSize::Large;
    AlignmentOverlay alignment(&overlay, dashboard.popup, dashboard.artwork.get());
    alignment.accept({true, "palm", "Hold View + Menu.", 10});
    alignment.render(true, 10);
    alignment.render(true, 10.25);
    assert(overlay.progress_texture && alignment.painted);
    const auto texture = overlay.progress_texture;
    const auto rect = alignment.spinner_bounds(*alignment.painted, 10.25, 10.30);
    constexpr int width = AlignmentOverlay::width, height = AlignmentOverlay::height;
    assert(rect.width * rect.height * 25 < width * height);
    const auto read = [&] {
        std::vector<uint32_t> pixels(width * height);
        glBindTexture(GL_TEXTURE_2D, texture);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
        assert(glGetError() == GL_NO_ERROR);
        return pixels;
    };
    const auto first = read();
    alignment.render(true, 10.30);
    assert(texture == overlay.progress_texture && state.textures_submitted == 5);
    const auto updated = read();
    assert(updated != first);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (x < rect.x || x >= rect.x + rect.width || y < rect.y || y >= rect.y + rect.height)
                assert(updated[y * width + x] == first[y * width + x]);
    CairoSurface expected(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height),
                          cairo_surface_destroy);
    auto *c = cairo_create(expected.get());
    cairo_select_font_face(c, "Motiva Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    alignment.paint(c, *alignment.painted, 10.30);
    cairo_destroy(c);
    cairo_surface_flush(expected.get());
    assert(std::memcmp(updated.data(), cairo_image_surface_get_data(expected.get()),
                       updated.size() * sizeof(uint32_t)) == 0);

    Vr vr;
    vr.overlay = &overlay;
    state.keyboard_target = "valve.steam.gamepadui.keyboard";
    std::vector<KeyboardState> observations;
    ControllerPointer pointer(
        vr, [&](Event event) { observations.push_back(std::get<KeyboardState>(event)); });
    pointer.keyboard_state({}, 11);
    assert(observations.empty());
    overlay.keyboard_visible = true;
    for (double t : {11.10, 11.11, 11.16})
        pointer.keyboard_state({}, t);
    assert(observations.size() == 2 && observations[0].visible && observations[1].visible);
    overlay.keyboard_visible = false;
    pointer.keyboard_state({}, 11.22);
    pointer.keyboard_state({}, 11.30);
    assert(observations.size() == 3 && !observations.back().visible);
}
