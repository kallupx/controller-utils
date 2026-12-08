#include "test_harness.h"
#include "app/application.h"
#include "platform/linux/error.h"
#include <cassert>
#include <limits>

namespace {
using namespace ct;
using namespace ct::ui;

struct FakeHost : ApplicationHost {
    struct Session final : TrackingSessionView {
        FakeHost &host;
        TrackingInputState input;
        explicit Session(FakeHost &owner) : host(owner) {
            status = "native fixture";
        }
        bool acquired() const override {
            return host.acquired;
        }
        std::optional<TrackingResume> checkpoint() const override {
            return host.checkpoint;
        }
        const TrackingInputState &input_state() const override {
            return input;
        }
        void controls(const std::optional<ControllerInput> &, bool enabled, bool typing) override {
            host.enabled = enabled;
            host.typing = typing;
            ++host.controls;
        }
        void update_options(const Settings &options) override {
            host.applied.push_back(options);
        }
        std::optional<BodyPoseMessage> step(const std::vector<ControllerInput> &) override {
            if (host.step_failure)
                std::rethrow_exception(host.step_failure);
            input = host.input;
            if (host.status)
                status = *host.status;
            return BodyPoseMessage{1099.99, 1100., {0, 0, -.4}, 1100., {1, 0, 0, 0}};
        }
        void acquire() override {
            ++host.acquires;
            if (host.acquire_fails)
                throw ConnectionError("native restart failed");
        }
        void recenter() override {
            ++host.recenters;
        }
        std::optional<ui::Feedback> presentation() override {
            return std::nullopt;
        }
        void close() override {
            ++host.closes;
            if (host.close_failure)
                throw std::runtime_error(*host.close_failure);
        }
    };

    double now = 100;
    bool acquired = true, focused = true, available = true, requested_system = false;
    bool enabled = false, typing = false, recording = false, progress_fails = false;
    bool acquire_fails = false, keyboard_pending = false, progress_available = false;
    unsigned tracks = 0, closes = 0, acquires = 0, recenters = 0, controls = 0, progress = 0;
    TrackingInputState input;
    std::optional<TrackingResume> checkpoint, requested_resume;
    std::optional<std::string> camera_error, close_failure, status;
    std::exception_ptr track_failure, step_failure;
    std::vector<Event> pending;
    std::vector<Command> commands;
    std::vector<Settings> saves, applied;
    std::vector<bool> autostarts;
    std::vector<std::string> shortcuts, logs;

    void send(Command command) override {
        commands.push_back(std::move(command));
    }
    void events(std::vector<Event> &events) override {
        events.clear();
        events.swap(pending);
    }
    void save(const Settings &options) override {
        saves.push_back(options);
    }
    void autostart(bool value) override {
        autostarts.push_back(value);
    }
    std::unique_ptr<TrackingSessionView>
    track(const Settings &, const std::optional<TrackingResume> &resume) override {
        requested_resume = resume;
        ++tracks;
        if (track_failure)
            std::rethrow_exception(track_failure);
        return std::make_unique<Session>(*this);
    }
    void shortcut(const std::string &name) override {
        progress_available = true;
        shortcuts.push_back(name);
    }
    bool dashboard_input() override {
        return focused;
    }
    bool local_input() override {
        return available;
    }
    bool system_input(bool value) override {
        return requested_system = value;
    }
    std::optional<std::string> camera_switch_error(bool ready) override {
        auto error = std::exchange(camera_error, {});
        return ready ? error : std::nullopt;
    }
    void shortcut_progress(std::optional<double> amount) override {
        if (!amount && !progress_available)
            return;
        progress_available = true;
        ++progress;
        if (progress_fails)
            throw std::runtime_error("animation unavailable");
    }
    void request_keyboard() override {
        keyboard_pending = true;
    }
    std::optional<std::string> keyboard_error() override {
        return {};
    }
    AppInfo app_info() override {
        return {"0.1.0", recording, false, false, {}};
    }
    bool debug_recording() const override {
        return recording;
    }
    void log(const std::string &text) override {
        logs.push_back(text);
    }
    template <class T> const T &last() const {
        for (auto it = commands.rbegin(); it != commands.rend(); ++it)
            if (const auto value = std::get_if<T>(&*it))
                return *value;
        throw std::logic_error("missing application command");
    }
    const Status &last_status() const {
        return *last<std::unique_ptr<Status>>();
    }
    size_t count(Operation op) const {
        return std::count_if(commands.begin(), commands.end(), [op](const Command &command) {
            const auto operation = std::get_if<Operation>(&command);
            return operation && *operation == op;
        });
    }
};

struct Scenario {
    FakeHost host;
    Application app;
    explicit Scenario(const Settings &settings = {}, bool background = true)
        : app(
              host, settings, background, [&] { return host.now; },
              [&] { return host.now + 1000; }) {}
    void step(bool awake = true, bool connected = true) {
        app.step(awake, connected, {});
    }
    void action(const std::string &name) {
        host.pending = {Action{name}};
        step();
    }
    void report(uint32_t buttons, double after = .01) {
        host.now += after;
        ControllerInput input{};
        input.received = host.now;
        input.report.buttons = buttons;
        app.step(true, true, {input});
    }
};

template <class Function> void rejects(Function function) {
    bool rejected = false;
    try {
        function();
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    assert(rejected);
}
} // namespace

TEST(application, routes_pointer_and_captures_alternate_in_dashboard) {
    ct::Settings options;
    options.steam_shortcuts = false;
    Scenario s(options);
    auto &host = s.host;
    host.focused = host.available = false;
    const auto toggles = [&] { return host.count(Operation::InputToggle); };
    const auto reports = [&](std::initializer_list<uint32_t> buttons) {
        for (auto mask : buttons)
            s.report(mask, .05);
    };
    reports({0, 0x80});
    assert(!host.requested_system && toggles() == 0);
    host.available = true;
    reports({0, 0x80});
    assert(toggles() == 0);
    host.focused = true;
    s.report(0x80);
    assert(toggles() == 0);
    reports({0, 0x80});
    assert(toggles() == 1);

    host.pending = {BindingEdit{"capture", BindingAction::Toggle, 1}};
    reports({0x80, 0, 0x100, 0x20100, 0x20000, 0});
    assert(s.app.options().effective_bindings()[BindingAction::Toggle][1] == 0x20100);
    assert(toggles() == 1);
    s.report(0x20100);
    assert(toggles() == 2);
    host.pending = {BindingEdit{"activation", BindingAction::Toggle, 1, BindingMode::Hold}};
    s.report(0x20100);
    const auto saved = s.app.options().effective_bindings();
    assert(saved.activation(BindingAction::Toggle, 0) == Activation::Press);
    assert(saved.activation(BindingAction::Toggle, 1) == Activation::CustomHold);
    reports({0, 0x20100, 0});
    assert(toggles() == 2);
    s.report(0x20000, .05);
    for (int i = 0; i < 20; ++i)
        s.report(0x20100, .05);
    assert(toggles() == 2);
    s.report(0x100, .05);
    assert(toggles() == 3);
    reports({0, 0x80});
    assert(toggles() == 4);
    reports({0, 0x10004});
    assert(host.keyboard_pending);
    reports({0, 0x10000, 0});
    assert(host.shortcuts.size() == 1);
}

TEST(application, slider_changes_reach_session_and_debounce_disk_saves) {
    Scenario s;
    auto &host = s.host;
    s.step();
    assert(host.saves.empty());
    host.pending = {PointerAngle{-27}};
    s.step();
    s.step();
    assert(s.app.options().pointer_angle_deg == -27 && host.tracks == 1);
    assert(host.applied.size() == 1 && host.saves.empty());
    host.now += .2;
    host.pending = {TrackpadSensitivity{150}};
    s.step();
    assert(host.applied.size() == 2 && host.saves.empty());
    assert(s.app.options().trackpad_sensitivity_percent == 150);
    assert(host.applied.back().trackpad_sensitivity_percent == 150);
    assert(host.last_status().trackpad_sensitivity_percent == 150);
    host.now += .39;
    s.step();
    assert(host.saves.empty());
    host.now += .02;
    s.step();
    assert(host.saves.size() == 1 && host.saves.back().trackpad_sensitivity_percent == 150);
    host.pending = {PointerAngle{-12}, PopupChanged{{PopupSize::Off, PopupPosition::Left}}};
    s.step();
    assert((s.app.options().popup.size == PopupSize::Off &&
            s.app.options().popup.position == PopupPosition::Left));
    assert(host.tracks == 1 && host.saves.size() == 2 && host.applied.size() == 3);
    assert(host.saves.back().pointer_angle_deg == -12);
    host.pending = {PointerAngle{10}};
    s.step();
    s.app.close();
    assert(host.saves.size() == 3 && host.saves.back().pointer_angle_deg == 10);
}

TEST(application, resume_checkpoint_survives_sleep_and_disconnect) {
    Scenario s;
    auto &host = s.host;
    host.checkpoint = TrackingResume{"HEADSET", "CONTROLLER", {0, 1, -.4}, {0, 1, 0}, {}};
    s.step();
    assert(!host.requested_resume);
    host.now += .25;
    s.step(false, false);
    assert(host.last_status().message.find("Waiting for Frame's head tracking") !=
           std::string::npos);
    host.now += 60;
    s.step();
    assert(host.requested_resume && host.requested_resume->led == host.checkpoint->led);
    s.step(true, false);
    s.step(false, false);
    s.step();
    assert(host.requested_resume && host.requested_resume->led == host.checkpoint->led);
    s.step(false, false);
    s.action("acquire");
    assert(!host.requested_resume);
}

TEST(application, screenshot_respects_shortcut_setting) {
    for (bool enabled : {false, true}) {
        ct::Settings options;
        options.steam_shortcuts = enabled;
        Scenario s(options);
        for (uint32_t buttons : {0u, 0x10000u, 0x10200u, 0x10200u, 0x10000u, 0u})
            s.report(buttons);
        assert(s.host.shortcuts.size() == unsigned(enabled));
        if (enabled)
            assert(s.host.shortcuts.front() == "screenshot");
        assert(!s.host.keyboard_pending);
    }
}

TEST(application, camera_shortcut_waits_for_acquisition) {
    Scenario s;
    auto &host = s.host;
    host.acquired = false;
    constexpr uint32_t Camera = 0x10000 | ct::CameraSwitchButton;
    s.report(0);
    s.report(Camera);
    assert(host.shortcuts.empty());
    host.acquired = true;
    s.report(Camera);
    assert(host.shortcuts.empty());
    s.report(0);
    s.report(Camera);
    assert(host.shortcuts.size() == 1);
    host.camera_error = "The passthrough camera did not switch.";
    s.report(0, .25);
    assert(host.last_status().status_attention == true);
    host.pending = {Action{"acquire"}};
    s.report(Camera);
    assert(host.acquires == 1 && host.shortcuts.size() == 1);
    host.pending = {Action{"steam_shortcuts"}};
    s.report(0, .25);
    assert(!s.app.options().steam_shortcuts && host.last_status().status_attention == false);
}

TEST(application, pointer_activation_does_not_restart_tracking) {
    Scenario s;
    for (bool enabled : {true, false, true}) {
        s.host.pending = {PointerEnabled{enabled}};
        s.report(0);
        assert(s.host.tracks == 1 && s.host.closes == 0);
        assert(s.host.controls && s.host.enabled == enabled);
    }
}

TEST(application, consumes_keyboard_chord_in_report_batch) {
    Scenario s;
    s.report(0, 0);
    std::vector<ct::ControllerInput> batch;
    for (uint32_t mask : {0x10000u, 0x10004u, 0x10000u, 0u}) {
        batch.emplace_back();
        batch.back().received = (s.host.now += .01);
        batch.back().report.buttons = mask;
    }
    s.app.step(true, true, batch);
    assert(s.host.keyboard_pending && s.host.shortcuts.empty());
}

TEST(application, shortcut_runs_after_progress_failure) {
    Scenario s;
    s.host.progress_fails = true;
    s.report(0);
    for (int i = 0; i < 13; ++i)
        s.report(0x10000, .1);
    s.report(0, .1);
    assert(s.host.progress == 1 && s.host.shortcuts.size() == 1 && s.host.tracks == 1);
    assert(s.host.last_status().message.find("Shortcut animation unavailable") !=
           std::string::npos);
    assert(s.host.controls > 0);
}

TEST(application, validates_events_and_classifies_retry_errors) {
    assert(ct::retryable(ct::ConnectionError("disconnected")));
    assert(ct::retryable(ct::TimeoutError("late")));
    assert(ct::retryable(std::system_error(EIO, std::generic_category())));
    for (auto message : {"Headset asleep", "Camera worker stopped.", "Controller IMU stopped."})
        assert(ct::retryable(std::runtime_error(message)));
    assert(!ct::retryable(std::runtime_error("invalid camera calibration")));
    assert(!ct::retryable(std::invalid_argument("malformed input")));

    // Event types enforce field types and dimensions at construction.
    static_assert(std::is_same_v<decltype(PointerEnabled::enabled), bool>);
    static_assert(std::is_same_v<decltype(KeyboardState::visible), bool>);
    static_assert(std::is_same_v<decltype(PointerAngle::degrees), int>);
    static_assert(std::is_same_v<decltype(TrackpadSensitivity::percent), int>);
    static_assert(std::tuple_size_v<decltype(OriginChanged::transform)> == 12);
    for (const Event &event :
         {Event{PointerAngle{31}}, Event{TrackpadSensitivity{49}}, Event{TrackpadSensitivity{155}},
          Event{PopupChanged{{PopupSize(4), PopupPosition::Center}}},
          Event{PopupChanged{{PopupSize::Medium, PopupPosition(-1)}}},
          Event{KeyboardState{1100., true, false, true}},
          Event{KeyboardState{1100.021, true, true, true}},
          Event{BindingEdit{"activation", BindingAction::Select, 0, BindingMode::DoubleTap}},
          Event{BindingEdit{"activation", BindingAction::Realign}}, Event{OriginChanged{{1, 0}}}}) {
        Scenario s;
        s.step();
        assert(s.host.tracks == 1);
        s.host.pending = {event};
        rejects([&] { s.step(); });
        s.app.close();
        s.app.close();
        assert(s.host.closes == 1 && !s.app.running());
    }
}

TEST(application, repeated_connect_sleep_wake_and_stop) {
    for (unsigned cycle = 0; cycle < 5; ++cycle) {
        Scenario s;
        s.step(true, false);
        assert(s.host.tracks == 0 && s.app.cadence() == .02);
        s.step();
        assert(s.host.tracks == 1 && s.app.cadence() == .004);
        s.step(false);
        assert(s.host.closes == 1 && s.app.cadence() == .02);
        s.step();
        assert(s.host.tracks == 2);
        s.app.show_settings();
        s.step();
        assert(s.host.count(Operation::ShowSettings) == 1);
        s.app.stop();
        const auto controls = s.host.controls;
        const auto commands = s.host.commands.size();
        s.step();
        assert(s.host.commands.size() == commands && s.host.controls == controls);
        s.app.close();
        s.app.close();
        assert(s.host.closes == 2);
    }
}

TEST(application, recovers_and_closes_after_session_errors) {
    Scenario s;
    auto &host = s.host;
    s.step();
    rejects([&] { s.app.step(true, true, std::vector<ct::ControllerInput>(257)); });
    host.step_failure = std::make_exception_ptr(ct::ConnectionError("input lost"));
    host.close_failure = "restore failed";
    s.step();
    assert(host.closes == 1 && host.tracks == 1);
    host.step_failure = {};
    host.close_failure.reset();
    host.now += 4.99;
    s.step();
    assert(host.tracks == 1);
    host.now += .02;
    s.step();
    assert(host.tracks == 2);
    host.step_failure = std::make_exception_ptr(ct::CameraDisconnected());
    s.step();
    assert(host.closes == 2);
    host.step_failure = {};
    s.step();
    assert(host.tracks == 3);
    host.step_failure = std::make_exception_ptr(ct::CameraDisconnected());
    host.close_failure = "restore failed";
    s.step();
    s.step();
    assert(host.tracks == 3 && host.closes == 3);
    s.app.close();
    assert(host.closes == 3);
}

TEST(application, startup_foreground_controls_and_status) {
    for (bool enabled : {false, true}) {
        ct::Settings settings;
        settings.tracking_enabled = enabled;
        Scenario s(settings, false);
        auto &host = s.host;
        s.step(true, false);
        const auto &status = host.last_status();
        assert(status.gamepad_connected == false && status.enabled == enabled);
        assert(!host.last<Feedback>().active);
        assert(status.message == (enabled ? "Waiting for gamepad. Connect it to Frame by Bluetooth."
                                          : "Tracking disabled."));
        assert(host.count(Operation::ShowSettings) == 1 && host.last<AppInfo>().version == "0.1.0");
        assert(host.tracks == 0 && s.app.cadence() == .02);

        s.report(0x20, .21);
        const auto &controls = host.last<Controls>();
        assert(controls.buttons == 0x20 && std::abs(controls.time - (host.now + 1000)) < 1e-10);
        if (enabled) {
            const auto &pose = host.last<ct::ui::BodyPose>();
            assert(pose.optical_time == 1099.99 && pose.position_time == 1100. &&
                   pose.orientation_time == 1100.);
            assert((ct::Point{pose.model[12], pose.model[13], pose.model[14]} ==
                    ct::Point{0, 0, -.4f}));
        }
        assert(host.tracks == unsigned(enabled));
        const auto *last_status = &host.last_status();
        const auto infos =
            std::count_if(host.commands.begin(), host.commands.end(),
                          [](const Command &c) { return std::holds_alternative<AppInfo>(c); });
        host.now += .21;
        s.step();
        assert(&host.last_status() == last_status && infos == 1);
        assert(std::count_if(host.commands.begin(), host.commands.end(), [](const Command &c) {
                   return std::holds_alternative<AppInfo>(c);
               }) == 1);
        host.pending = {Quit{}};
        s.step();
        assert(!s.app.running());
        s.app.close();
        assert(host.closes == unsigned(enabled));
    }
}

TEST(application, settings_actions_reach_the_running_session) {
    ct::Settings settings;
    settings.smoothing_ms = 40;
    Scenario s(settings);
    s.step();
    s.action("input_toggle");
    assert(s.host.count(Operation::InputToggle) == 1);
    s.action("autostart");
    assert(!s.app.options().autostart && s.host.autostarts.size() == 2);
    s.action("pinned");
    s.action("steam_shortcuts");
    s.action("automatic_updates");
    assert(!s.app.options().pinned && !s.app.options().steam_shortcuts &&
           !s.app.options().automatic_updates);
    s.action("brightness_down");
    assert(s.app.options().brightness == 90);
    s.action("brightness_up");
    s.action("smoothing_down");
    assert(s.app.options().smoothing_ms == 30);
    s.action("smoothing_up");
    assert(s.app.options().brightness == 100 && s.app.options().smoothing_ms == 40);
    assert(s.host.applied.size() == 4);
    s.action("recenter");
    s.action("acquire");
    assert(s.host.recenters == 1 && s.host.acquires == 1);
    s.action("toggle");
    assert(s.host.closes == 1 && !s.app.options().tracking_enabled);
    assert(s.host.count(Operation::Hide) && s.host.count(Operation::InputOff));
    s.action("toggle");
    assert(s.host.tracks == 2 && s.app.options().tracking_enabled);
    assert(s.host.saves.size() == 10);
}

TEST(application, startup_retry_and_input_release_on_session_failure) {
    for (bool connection : {true, false}) {
        Scenario s;
        auto &host = s.host;
        host.track_failure = connection
                                 ? std::make_exception_ptr(ct::ConnectionError("startup not ready"))
                                 : std::make_exception_ptr(std::runtime_error("startup not ready"));
        s.step();
        assert(host.tracks == 1 && host.last<Feedback>().state == "error");
        assert(host.last_status().message == "startup not ready");
        host.track_failure = {};
        host.now += connection ? 4.99 : 14.99;
        s.step();
        assert(host.tracks == 1);
        host.now += .02;
        s.step();
        assert(host.tracks == 2);
        host.pending = {PointerEnabled{true}};
        s.report(0);
        assert(host.enabled);
        host.step_failure = std::make_exception_ptr(ct::ConnectionError("tracking disconnected"));
        s.report(0x80);
        assert(host.closes == 1 && host.count(Operation::InputOff));
        host.step_failure = {};
        s.report(0, 5.01);
        assert(!host.enabled && host.tracks == 3);
    }
    for (bool restart : {false, true}) {
        Scenario s;
        s.report(0);
        s.host.acquire_fails = restart;
        if (!restart)
            s.host.close_failure = "HID restore failed";
        s.host.pending = {Action{restart ? "acquire" : "toggle"}};
        s.report(0, .21);
        assert(s.host.acquires == unsigned(restart) && s.host.closes == 1);
        assert(s.host.last_status().status_attention == true);
        assert(s.host.logs.back() == (restart ? "native restart failed" : "HID restore failed"));
        s.app.close();
        assert(s.host.closes == 1);
    }
}

TEST(application, pointer_capture_rejects_reserved_steam_and_recovers) {
    Scenario s;
    const BindingEdit capture{"capture", BindingAction::Toggle, 0};
    s.host.pending = {capture};
    s.report(0);
    s.report(0x10000);
    s.report(0);
    assert(s.host.last_status().binding_message == "Reserved button. Choose a different binding.");
    assert(s.app.options().pointer_buttons == 0x80u);
    s.action("steam_shortcuts");
    s.host.pending = {capture};
    s.report(0);
    s.report(0x20000);
    s.report(0);
    assert(s.app.options().pointer_buttons == 0x20000u);
    s.action("steam_shortcuts");
    assert(s.app.options().steam_shortcuts);
}

TEST(application, typing_suspends_pointer_and_publishes_health) {
    Scenario s;
    auto &host = s.host;
    host.pending = {KeyboardState{1100., true, true, true}, PointerEnabled{true}};
    s.report(0);
    assert(host.logs.empty());
    host.recording = true;
    host.input.keyboard_health = "recovering";
    s.report(0x00200000, .18);
    assert(host.last<KeyboardTyping>().active && !host.enabled && host.typing);
    assert(host.logs.size() == 1 && host.logs[0].find("keyboard_health") != std::string::npos);
    s.report(0);
    s.report(0, .19);
    assert(host.last_status().status_attention == true);
    s.report(0, .02);
    assert(!host.last<KeyboardTyping>().active && host.enabled);
}

TEST(application, status_utf8_attention_and_origin_preserve_session) {
    Scenario s;
    std::string text;
    for (unsigned i = 0; i < 239; ++i)
        text += "ä";
    auto &host = s.host;
    host.status = text + ";\xe2\x80\x94";
    host.input.error = "input unavailable";
    s.report(0);
    assert(host.last_status().message == text + ".");
    assert(host.last_status().status_attention == true);
    const auto previous_controls = host.last<Controls>().time;
    host.input.error.reset();
    host.pending = {OriginChanged{{1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0}}};
    s.app.show_settings();
    host.now += .3;
    s.step();
    assert(host.count(Operation::ShowSettings) && host.tracks == 1 && host.closes == 0);
    assert(host.last<Controls>().time == previous_controls);
    assert(host.last_status().status_attention == false);
}
