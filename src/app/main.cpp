#include "runner.h"
#include "steamvr/arcturus.h"
#include "ui/renderer.h"
#include <cstdlib>
#include <iostream>
#include <thread>
#include <sys/stat.h>

namespace {
std::filesystem::path home_directory() {
    const char *home = std::getenv("HOME");
    if (!home || home[0] != '/')
        throw std::runtime_error("Cannot locate the application home directory");
    return std::filesystem::canonical(home);
}
} // namespace

int main(int argc, char **argv) {
    const std::string_view arg = argc == 2 ? argv[1] : "";
    if (arg == "--camera-switch-worker")
        return ct::camera_switch_worker();
    std::filesystem::path data;
    try {
        if (arg == "--guard-cursor-width")
            return ct::guard_cursor_width();
        const bool registration =
            arg == "--register" || arg == "--unregister" || arg == "--prepare-registration";
        if (argc > 2 || (argc == 2 && arg != "--show" && arg != "--background" && !registration))
            throw std::invalid_argument(
                "usage: controller-utils "
                "[--show|--background|--register|--unregister|--prepare-registration]");
        umask(0077);
        const auto executable = std::filesystem::canonical("/proc/self/exe");
        const auto root = executable.parent_path();
        data = root.parent_path() / "app-data";
        ct::SignalQueue signals{SIGUSR1, SIGTERM, SIGINT, SIGHUP};
        ct::ApplicationLock lock(data / "app.lock");
        if (registration) {
            if (!lock.primary())
                throw std::runtime_error("Close Controller Utils before changing registration");
            const auto home = home_directory();
            if (arg == "--prepare-registration") {
                ct::ApplicationRegistration::prepare(root, home);
                return 0;
            }
            ct::Runtime runtime;
            ct::ApplicationRegistration app(*static_cast<vr::IVRApplications *>(
                runtime.interface(vr::IVRApplications_Version)));
            if (arg == "--register")
                app.install(root, home, ct::load_settings(data / "settings.json").autostart);
            else
                app.remove(root, home);
            ct::json::Value result(json_object_new_object());
            ct::json::set(result.get(), "operation", arg);
            ct::json::set(result.get(), "success", true);
            std::cout << ct::json::encode(result.get()) << '\n';
            return 0;
        }
        if (!lock.primary()) {
            if (arg != "--background")
                if (!lock.show_running(executable))
                    throw std::runtime_error("Controller Utils is already starting");
            return 0;
        }
        lock.publish();
        ct::Runtime runtime(true);
        if (std::filesystem::exists(root / "controller-utils.vrmanifest")) {
            auto &api =
                *static_cast<vr::IVRApplications *>(runtime.interface(vr::IVRApplications_Version));
            if (!api.IsApplicationInstalled(ct::ApplicationKey)) {
                ct::ApplicationRegistration(api).install(
                    root, home_directory(), ct::load_settings(data / "settings.json").autostart);
            }
        }
        ct::ControllerReader reader;
        ct::ui::Presentation presentation;
        ct::NativeApplicationHost host(runtime, reader, lock, presentation, root, data);
        ct::ui::Renderer renderer(runtime, presentation, root);
        std::exception_ptr control_failure, render_failure;
        std::thread control([&] {
            try {
                ct::run_application(host, runtime, reader, signals, data, arg == "--background");
            } catch (...) {
                control_failure = std::current_exception();
            }
            presentation.close();
        });
        try {
            renderer.run();
        } catch (...) {
            render_failure = std::current_exception();
        }
        presentation.close();
        control.join();
        if (render_failure)
            std::rethrow_exception(render_failure);
        if (control_failure)
            std::rethrow_exception(control_failure);
        return 0;
    } catch (const std::exception &error) {
        if (!data.empty())
            ct::DebugLog(data).event("App failed: " + std::string(error.what()));
        std::cerr << "Controller Utils: " << error.what() << '\n';
        return 1;
    }
}
