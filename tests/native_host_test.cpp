#include "test_harness.h"
#include "fake_openvr.h"
#include "app/runner.h"
#include "platform/linux/files.h"
#include "fake_controller.h"
#include <thread>
#include <chrono>

namespace {
namespace j = ct::json;
struct Log {
    unsigned keyboard_requests = 0;
    bool keyboard_closed = false;
    bool keyboard_running = true;
    std::optional<std::string> keyboard_failure;
    std::string keyboard_overlay;
    unsigned system_requests = 0;
    unsigned system_keyboard_requests = 0;
    bool system_keyboard_ready = false;
    bool system_closed = false;
    uint32_t system_tap = 0;
};
struct CameraSwitchFixture {
    unsigned launches = 0;
    bool destroyed = false;
    std::optional<int> status;
    std::vector<std::string> messages;
};
class CameraSwitchChild final : public ct::ChildChannel {
    std::shared_ptr<CameraSwitchFixture> fixture_;

  public:
    explicit CameraSwitchChild(std::shared_ptr<CameraSwitchFixture> fixture)
        : fixture_(std::move(fixture)) {}
    ~CameraSwitchChild() override {
        fixture_->destroyed = true;
    }
    std::optional<int> exit_status() override {
        return fixture_->status;
    }
    void send(const std::string &) override {}
    std::vector<j::Value> poll() override {
        std::vector<j::Value> result;
        for (const auto &message : fixture_->messages)
            result.push_back(j::parse(message));
        fixture_->messages.clear();
        return result;
    }
    std::vector<j::Value> close(const std::string &, double) override {
        return {};
    }
};
class SteamUi final : public ct::SteamUiSession {
    std::shared_ptr<Log> log_;
    bool system_;

  public:
    explicit SteamUi(std::shared_ptr<Log> log, bool system = false)
        : log_(std::move(log)), system_(system) {}
    bool running() const override {
        return system_ ? true : log_->keyboard_running;
    }
    void send(const ct::FilterRequest &request) override {
        CHECK(system_ && request.system_only && request.enabled && !request.details);
        log_->system_tap = request.tap;
    }
    void request_keyboard() override {
        CHECK(system_);
        ++log_->system_keyboard_requests;
    }
    std::vector<ct::FilterEvent> poll() override {
        if (system_)
            return {ct::FilterState{true, 3, "TEST1234", ct::monotonic_time()}};
        if (log_->keyboard_failure)
            return {ct::FilterError{*log_->keyboard_failure}};
        if (!log_->keyboard_overlay.empty())
            return {ct::FilterState{false, -1, "keyboard-shortcut", ct::monotonic_time(), "off",
                                    log_->keyboard_overlay}};
        return {};
    }
    std::vector<ct::FilterEvent> poll_keyboard() override {
        CHECK(system_);
        if (!log_->system_keyboard_ready)
            return {};
        log_->system_keyboard_ready = false;
        if (log_->keyboard_failure)
            return {ct::FilterError{*log_->keyboard_failure}};
        return {ct::FilterState{false, -1, "TEST1234", ct::monotonic_time(), "off",
                                log_->keyboard_overlay}};
    }
    void close() override {
        if (system_)
            log_->system_closed = true;
        else
            log_->keyboard_closed = true;
    }
};
ct::ChildFactory children() {
    return [](const std::vector<std::string> &) -> std::unique_ptr<ct::ChildChannel> {
        throw std::logic_error("Unexpected helper process in native host fixture");
    };
}
ct::SteamUiFactory steam_ui(const std::shared_ptr<Log> &log) {
    return [log](const std::string &serial, bool keyboard) {
        if (!keyboard) {
            CHECK(serial == "TEST1234");
            ++log->system_requests;
            return std::make_unique<SteamUi>(log, true);
        }
        CHECK(serial == "keyboard-shortcut" && keyboard);
        ++log->keyboard_requests;
        return std::make_unique<SteamUi>(log);
    };
}
struct HostFixture {
    std::shared_ptr<Log> log = std::make_shared<Log>();
    ct::ApplicationLock lock;
    ct::Runtime runtime;
    ct::ControllerReader reader;
    ct::ui::Presentation presentation;
    ct::NativeApplicationHost host;

    HostFixture(const ct_test::Library &fake, const std::filesystem::path &data,
                bool overlay = false, ct::ChildFactory child_factory = children(),
                std::function<std::shared_ptr<ct::ControllerDevice>()> open = {})
        : lock(data / "app.lock"), runtime(overlay, fake.path), reader(std::move(open)),
          host(runtime, reader, lock, presentation, data.parent_path() / "app", data,
               std::move(child_factory), steam_ui(log)) {}
};
} // namespace
TEST(native_host, behavior) {
    const ct::test::TempDir directory("native-host");
    const auto &root = directory.path;
    const auto app = root / "app", data = root / "app-data";
    std::filesystem::create_directories(app / "assets");
    std::filesystem::create_directory(data);
    ct::atomic_write(app / "release.json",
                     R"({"version":"0.1.0","sequence":1,"platform":"linuxarm64"})");
    const ct_test::Library fake;
    auto &state = fake.state();
    const auto before = ct::test::fd_count();
    {
        state.reset();
        auto hid = std::make_shared<ct::test::FakeState>();
        ct::SignalQueue signals{SIGUSR1, SIGTERM, SIGINT, SIGHUP};
        auto camera = std::make_shared<CameraSwitchFixture>();
        auto debug = std::make_shared<CameraSwitchFixture>();
        std::vector<std::string> debug_jobs;
        const auto child_factory =
            [&](const std::vector<std::string> &command) -> std::unique_ptr<ct::ChildChannel> {
            if (command.size() == 5 && command[2] == (app / "optical/frame_debug.py").string()) {
                CHECK(command.back() == data.string());
                debug_jobs.push_back(command[3]);
                return std::make_unique<CameraSwitchChild>(debug);
            }
            if (command.back() != "--camera-switch-worker")
                return children()(command);
            CHECK(command == (std::vector<std::string>{(app / "controller-utils").string(),
                                                       "--camera-switch-worker"}));
            ++camera->launches;
            camera->destroyed = false;
            return std::make_unique<CameraSwitchChild>(camera);
        };
        HostFixture fixture(fake, data, false, child_factory, [&] {
            return std::make_shared<ct::ControllerDevice>(
                std::make_unique<ct::test::FakeTransport>(hid));
        });
        auto &host = fixture.host;
        const auto &log = fixture.log;
        fixture.lock.publish();
        fixture.reader.poll(true);
        const auto debug_info = [&] { return host.app_info(); };
        CHECK(!debug_info().recording && !debug_info().debug_available);
        host.debug_action(true);
        CHECK(debug_jobs.empty() && !std::filesystem::exists(data / "debug-capture.json"));
        host.debug_action(false);
        CHECK(debug_info().recording && debug_info().debug_busy && ct::DebugLog(data).recording());
        host.debug_action(false);
        debug->status = 0;
        debug->messages = {R"({"message":"Recording."})"};
        CHECK(debug_info().debug_message == "Recording.");
        host.debug_action(true);
        debug->messages = {R"({"message":"Saved in Downloads."})"};
        CHECK(debug_info().debug_message == "Saved in Downloads." && debug_info().recording);
        host.debug_action(false);
        debug->messages = {R"({"message":"Saved in Downloads."})"};
        CHECK(!debug_info().recording && debug_info().debug_available &&
              !ct::DebugLog(data).recording());
        CHECK(debug_jobs == (std::vector<std::string>{"snapshot", "save", "save"}));
        CHECK(!host.system_input(false) && log->system_requests == 0);
        CHECK(host.system_input(true) && log->system_requests == 1);
        const auto feature_reads = hid->feature_reads;
        const auto commands = hid->commands.size();
        for (unsigned tick = 0; tick < 5; ++tick)
            CHECK(host.system_input(true));
        CHECK(hid->feature_reads == feature_reads && hid->commands.size() == commands &&
              log->system_requests == 1);
        host.shortcut("dashboard");
        CHECK(log->system_tap == 1);
        host.request_keyboard();
        host.request_keyboard();
        CHECK(log->keyboard_requests == 0 && log->system_keyboard_requests == 1 &&
              !host.keyboard_error());
        log->system_keyboard_ready = true;
        log->keyboard_failure = "reused keyboard failure";
        CHECK(host.keyboard_error() == "reused keyboard failure");
        CHECK(!host.keyboard_error() && host.system_input(true));
        log->keyboard_failure.reset();
        host.request_keyboard();
        CHECK(log->system_keyboard_requests == 2 && log->keyboard_requests == 0);
        log->system_keyboard_ready = true;
        CHECK(!host.keyboard_error() && host.system_input(true));
        CHECK(!state.home_passthrough);
        for (bool enabled : {true, false}) {
            host.shortcut("passthrough");
            CHECK_EQ(state.home_passthrough, enabled);
        }
        CHECK(!state.scene_passthrough);
        state.camera_setting_denied = true;
        CHECK_THROWS(std::exception, host.shortcut("passthrough"));
        state.camera_setting_denied = false;
        CHECK(!state.home_passthrough && !state.scene_passthrough);
        host.shortcut("recenter");
        CHECK(state.zero_pose_resets == 2);
        state.scene = true;
        host.shortcut("passthrough");
        state.scene = false;
        CHECK(!state.home_passthrough && state.scene_passthrough);
        state.no_home_camera_setting = true;
        host.shortcut("passthrough");
        state.no_home_camera_setting = false;
        CHECK(!state.home_passthrough && !state.scene_passthrough);
        state.mailbox_send_failure = true;
        CHECK_THROWS(std::exception, host.shortcut("passthrough"));
        host.shortcut("recenter");
        state.mailbox_send_failure = false;
        CHECK(state.zero_pose_resets == 4 && !state.home_passthrough);
        host.shortcut("camera_switch");
        host.shortcut("camera_switch");
        CHECK(camera->launches == 1 && !host.camera_switch_error(true));
        camera->status = 256;
        camera->messages = {R"({"error":"Camera disconnected."})"};
        CHECK(host.camera_switch_error(true) == "Camera disconnected.");
        CHECK(camera->destroyed && !host.camera_switch_error(true));
        camera->status.reset();
        host.shortcut("camera_switch");
        CHECK(camera->launches == 2 && !camera->destroyed);
        CHECK(!host.camera_switch_error(false) && camera->destroyed);
        CHECK(!host.system_input(false) && log->system_closed);
        host.close();
    }
    {
        ct::atomic_write(app / "frame_update.py", "");
        HostFixture fixture(fake, data, false, {});
        auto &host = fixture.host;
        const auto path = data / "frame-update.json";
        CHECK(host.update_info(false, false)->message ==
              "Check for a new Controller Utils release.");
        ct::atomic_write(path, R"({"state":"busy","message":"Checking."})");
        CHECK(host.update_info(false, false)->busy);
        std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() -
                                                   std::chrono::minutes(13));
        const auto stale = host.update_info(false, false);
        CHECK(!stale->busy && stale->message == "The update stopped. Check for updates to retry.");
        ct::atomic_write(path, R"({"state":"ready","message":"Available"})");
        const auto ready = host.update_info(false, false);
        CHECK(ready->ready && !ready->busy && ready->message == "Available");
        std::filesystem::remove(path);
        CHECK(!host.update_info(false, false)->ready);
        std::filesystem::remove(app / "frame_update.py");
    }
    for (unsigned cycle = 0; cycle < 5; ++cycle) {
        state.reset();
        ct::save_settings(data / "settings.json", {});
        unsigned device_opens = 0;
        {
            ct::SignalQueue signals{SIGUSR1, SIGTERM, SIGINT, SIGHUP};
            HostFixture fixture(fake, data, false, children(),
                                [&]() -> std::shared_ptr<ct::ControllerDevice> {
                                    ++device_opens;
                                    throw std::runtime_error("No test controller");
                                });
            auto &presentation = fixture.presentation;
            fixture.lock.publish();
            for (const auto name : {"autostart", "pinned", "toggle"})
                presentation.emit(ct::ui::Action{name});
            const ct::ui::PopupSettings popup{ct::ui::PopupSize::Medium,
                                              ct::ui::PopupPosition::Center};
            presentation.emit(ct::ui::PopupChanged{popup});
            bool status = false, updates = false, show = false;
            std::thread ui([&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                std::vector<ct::ui::Command> commands;
                while (presentation.running() && std::chrono::steady_clock::now() < deadline) {
                    presentation.commands(commands);
                    for (const auto &message : commands) {
                        if (const auto next =
                                std::get_if<std::unique_ptr<ct::ui::Status>>(&message))
                            status |= !((*next)->popup != popup);
                        updates |= std::holds_alternative<ct::ui::AppInfo>(message);
                        if (const auto op = std::get_if<ct::ui::Operation>(&message))
                            show |= *op == ct::ui::Operation::ShowSettings;
                    }
                    if (status && updates && show) {
                        presentation.emit(ct::ui::Quit{});
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                presentation.close();
            });
            int result;
            try {
                result = ct::run_application(fixture.host, fixture.runtime, fixture.reader, signals,
                                             data, false);
            } catch (...) {
                presentation.close();
                ui.join();
                throw;
            }
            ui.join();
            CHECK_EQ(result, 0);
            CHECK(!device_opens && !presentation.running());
            CHECK(state.identified == 1 && state.startup_calls == 2 && !state.startup_enabled);
            CHECK(state.pose_calls >= 1);
            const auto settings = ct::load_settings(data / "settings.json");
            CHECK(!settings.autostart && !settings.pinned && !settings.tracking_enabled);
            CHECK(!(settings.popup != popup));
            CHECK(status && updates && show);
        }
        CHECK(state.shutdown == 1 && ct::test::fd_count() == before);
    }
    {
        state.reset();
        ct::SignalQueue signals{SIGUSR1};
        HostFixture fixture(fake, data);
        auto &host = fixture.host;
        const auto &log = fixture.log;
        host.request_keyboard();
        host.request_keyboard();
        CHECK(log->keyboard_requests == 1 && !host.keyboard_error());
        log->keyboard_running = false;
        log->keyboard_failure = "fixture keyboard failure";
        CHECK(host.keyboard_error() == "fixture keyboard failure");
        CHECK(log->keyboard_closed && !host.keyboard_error());
        log->keyboard_running = true;
        host.request_keyboard();
        CHECK(log->keyboard_requests == 2);
        host.close_keyboard();
        CHECK(log->keyboard_closed);
        CHECK(host.app_info().version == "0.1.0");
        host.close();
        CHECK(!fixture.presentation.running());
    }
    {
        state.reset();
        HostFixture fixture(fake, data, true);
        auto &host = fixture.host;
        const auto &log = fixture.log;
        log->keyboard_running = false;
        log->keyboard_overlay = "gamescope.gamescope-0.window.62";
        state.keyboard_target = log->keyboard_overlay.c_str();
        host.request_keyboard();
        CHECK(!host.keyboard_error());
        CHECK(state.keyboard_shown == 1 && state.keyboard_positioned == 1);
        CHECK(!host.keyboard_error() && state.keyboard_shown == 1);
        state.keyboard_failure = true;
        host.request_keyboard();
        const auto failure = host.keyboard_error();
        CHECK(failure && failure->find("Could not open the window keyboard") != std::string::npos);
        CHECK(state.keyboard_shown == 2 && state.keyboard_positioned == 1);
        state.keyboard_failure = false;
        state.keyboard_target = nullptr;
        host.request_keyboard();
        CHECK(host.keyboard_error() == "The focused window is no longer available");
        CHECK(state.keyboard_shown == 2);
        host.close();
    }
    for (auto failure : {&ct_test::State::identify_failure, &ct_test::State::startup_failure}) {
        state.reset();
        auto log = std::make_shared<Log>();
        ct::SignalQueue signals{SIGUSR1, SIGTERM, SIGINT, SIGHUP};
        ct::ApplicationLock lock(data / "app.lock");
        ct::Runtime runtime(false, fake.path);
        ct::ControllerReader reader;
        ct::ui::Presentation presentation;
        state.*failure = true;
        CHECK_THROWS(std::exception, [&] {
            ct::NativeApplicationHost host(runtime, reader, lock, presentation, app, data,
                                           children(), steam_ui(log));
            ct::run_application(host, runtime, reader, signals, data, false);
        }());
        state.*failure = false;
        if (failure == &ct_test::State::identify_failure)
            CHECK(log->keyboard_requests == 0);
        else
            CHECK(!presentation.running());
    }
    CHECK(ct::test::fd_count() == before);
}
