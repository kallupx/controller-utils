#include "test_harness.h"
#include "fake_openvr.h"
#include "ui/renderer.h"
#include "platform/linux/resource.h"
#include "ui/button_glyphs.h"
#include <fontconfig/fontconfig.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <thread>

namespace {
const bool cleanup_registered = [] {
    ct::test::cleanup = [] {
        ButtonGlyphs::instance().cache.clear();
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
            ct::Runtime runtime(true, library);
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
            ct::BodyPose pose;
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
            assert(rendered && state.textures_submitted >= 3 && !state.shutdown);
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
