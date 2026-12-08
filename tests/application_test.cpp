#include "test_harness.h"
#include "app/application.h"
#include "controller/reader.h"
#include "platform/linux/error.h"
#include "ui/messages.h"
#include <cassert>

namespace {
namespace j = ct::json;
class Host : public ct::ApplicationHost {
    class Session final : public ct::TrackingSessionView {
        Host &host_;
        ct::TrackingInputState input_;

      public:
        explicit Session(Host &host) : host_(host) {
            status = "native fixture";
        }
        bool acquired() const override {
            return host_.acquisition_complete;
        }
        std::optional<ct::TrackingResume> checkpoint() const override {
            return host_.checkpoint;
        }
        const ct::TrackingInputState &input_state() const override {
            return input_;
        }
        void controls(const std::optional<ct::ControllerInput> &input, bool enabled,
                      bool typing) override {
            auto value = json_object_new_array();
            json_object_array_add(value, input ? json_object_new_double(input->received) : nullptr);
            json_object_array_add(value, json_object_new_boolean(enabled));
            json_object_array_add(value, json_object_new_boolean(typing));
            host_.record("controls", value);
        }
        void update_options(const ct::Settings &options) override {
            host_.record("options", options.to_json().release());
        }
        std::optional<ct::BodyPoseMessage> step(const std::vector<ct::ControllerInput> &) override {
            host_.record("step");
            if (auto error = j::find(host_.current, "input_error"))
                input_.error = j::string(error);
            else
                input_.error.reset();
            if (auto health = j::find(host_.current, "keyboard_health"))
                input_.keyboard_health = j::string(health);
            else
                input_.keyboard_health = "off";
            if (auto text = j::find(host_.current, "status"))
                status = j::string(text);
            return ct::BodyPoseMessage{1099.99, 1100., {0, 0, -.4}, 1100., {1, 0, 0, 0}};
        }
        void acquire() override {
            host_.record("acquire");
        }
        void recenter() override {
            host_.record("recenter");
        }
        j::Value presentation() override {
            return {};
        }
        void close() override {
            host_.record("close");
        }
    };

  public:
    double now = 100;
    json_object *current = nullptr;
    j::Value trace{json_object_new_array()};
    bool acquisition_complete = true;
    bool keyboard_pending = false;
    bool progress_available = false;
    std::optional<ct::TrackingResume> checkpoint, requested_resume;
    void record(const char *name, json_object *value = nullptr) {
        auto row = json_object_new_array();
        json_object_array_add(row, json_object_new_string(name));
        json_object_array_add(row, value);
        json_object_array_add(trace.get(), row);
        auto failures = current ? j::find(current, "fail") : nullptr;
        if (auto error = failures ? j::find(failures, name) : nullptr) {
            const auto text = j::string(j::field(error, "message"));
            const auto kind = j::string(j::field(error, "kind"));
            if (kind == "camera_disconnected")
                throw ct::CameraDisconnected();
            if (kind == "connection")
                throw ct::ConnectionError(text);
            throw std::runtime_error(text);
        }
    }
    void send(j::Value value) override {
        record("send", value.release());
    }
    std::vector<j::Value> events() override {
        std::vector<j::Value> result;
        if (auto events = j::find(current, "events"))
            for (size_t i = 0; i < j::array_size(events); ++i)
                result.emplace_back(json_object_get(j::item(events, i)));
        return result;
    }
    void save(const ct::Settings &options) override {
        record("save", options.to_json().release());
    }
    void autostart(bool enabled) override {
        record("autostart", json_object_new_boolean(enabled));
    }
    std::unique_ptr<ct::TrackingSessionView>
    track(const ct::Settings &, const std::optional<ct::TrackingResume> &resume) override {
        requested_resume = resume;
        record("track");
        return std::make_unique<Session>(*this);
    }
    void shortcut(const std::string &action) override {
        progress_available = true;
        record("shortcut", json_object_new_string(action.c_str()));
    }
    bool system_input(bool enabled) override {
        return enabled;
    }
    void shortcut_progress(std::optional<double> amount) override {
        if (!amount && !progress_available)
            return;
        progress_available = true;
        record("progress", j::value(amount));
    }
    void request_keyboard() override {
        if (!keyboard_pending) {
            record("keyboard_request");
            keyboard_pending = true;
        }
    }
    std::optional<std::string> keyboard_error() override {
        return std::nullopt;
    }
    j::Value app_info() override {
        return j::parse(R"({"op":"app_info","version":"0.1.0"})");
    }
    void log(const std::string &text) override {
        try {
            auto parsed = j::parse(text);
            record("log", parsed.release());
        } catch (const std::invalid_argument &) {
            record("log", json_object_new_string(text.c_str()));
        }
    }
};

size_t count(const Host &host, const char *kind) {
    size_t result = 0;
    for (size_t i = 0; i < j::array_size(host.trace.get()); ++i)
        result += j::string(j::item(j::item(host.trace.get(), i), 0)) == kind;
    return result;
}
template <class Function> void rejects(Function function) {
    bool rejected = false;
    try {
        function();
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    assert(rejected);
}
void event_boundary(const std::string &event) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    assert(count(host, "track") == 1);
    current = j::parse("{\"events\":[" + event + "]}");
    host.current = current.get();
    rejects([&] { app.step(true, true, {}); });
    app.close();
    app.close();
    assert(count(host, "close") == 1);
    assert(!app.running());
}
} // namespace
namespace {
struct Scenario {
    Host host;
    j::Value current = j::parse("{}");
    ct::Application app;

    explicit Scenario(const ct::Settings &settings = {}, bool background = true)
        : app(
              host, settings, background, [&] { return host.now; },
              [&] { return host.now + 1000; }) {
        host.current = current.get();
    }
    void events(const std::string &text) {
        current = j::parse(text);
        host.current = current.get();
    }
    void action(const std::string &name) {
        events(R"({"events":[{"op":"action","action":")" + name + R"("}]})");
        app.step(true, true, {});
        events("{}");
    }
    void report(uint32_t buttons, double after = .01) {
        host.now += after;
        ct::ControllerInput input{};
        input.received = host.now;
        input.report.buttons = buttons;
        app.step(true, true, {input});
    }
    json_object *last(const char *kind, const char *op = nullptr) const {
        for (size_t i = j::array_size(host.trace.get()); i > 0; --i) {
            const auto row = j::item(host.trace.get(), i - 1);
            if (j::string(j::item(row, 0)) != kind)
                continue;
            const auto data = j::item(row, 1);
            if (!op || j::string(j::field(data, "op")) == op)
                return data;
        }
        throw std::logic_error(std::string("missing application event ") + (op ? op : kind));
    }
};
} // namespace

TEST(application, routes_pointer_and_captures_alternate_in_dashboard) {
    class RoutedHost final : public Host {
      public:
        bool focused_dashboard = false, available = false, requested_system = false;
        bool dashboard_input() override {
            return focused_dashboard;
        }
        bool local_input() override {
            return available;
        }
        bool system_input(bool enabled) override {
            requested_system = enabled;
            return enabled;
        }
    } host;
    auto event = j::parse("{}");
    host.current = event.get();
    ct::Settings options;
    options.steam_shortcuts = false;
    ct::Application app(
        host, options, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    const auto report = [&](uint32_t buttons) {
        ct::ControllerInput input{};
        host.now += .05;
        input.received = host.now;
        input.report.buttons = buttons;
        app.step(true, true, {input});
    };
    const auto operations = [&](const char *op) {
        size_t matched = 0;
        for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
            const auto row = j::item(host.trace.get(), i);
            if (j::string(j::item(row, 0)) == "send" &&
                j::string(j::field(j::item(row, 1), "op")) == op)
                ++matched;
        }
        return matched;
    };
    // A focused VR game retains the physical stream and Steam's system button.
    report(0);
    report(0x80);
    assert(!host.requested_system && operations("input_toggle") == 0);
    // A flat stream may have no scene, so R4 still needs the local dashboard.
    host.available = true;
    report(0);
    report(0x80);
    assert(operations("input_toggle") == 0);
    host.focused_dashboard = true;
    report(0x80);
    assert(operations("input_toggle") == 0);
    report(0);
    report(0x80);
    assert(operations("input_toggle") == 1);

    event = j::parse(
        R"({"events":[{"op":"binding_edit","kind":"capture","action":"ui_control","slot":1}]})");
    host.current = event.get();
    report(0x80); // Already held when the UI starts capture.
    event = j::parse("{}");
    host.current = event.get();
    report(0);
    report(0x100);
    report(0x20100);
    report(0x20000);
    report(0);
    assert(app.options().effective_bindings()[ct::BindingAction::Toggle][1] == 0x20100);
    assert(operations("input_toggle") == 1);
    report(0x20100);
    assert(operations("input_toggle") == 2);

    // Update the alternate through the same event as the activation picker.
    j::Value edited(json_object_new_object());
    auto events = json_object_new_array();
    json_object_array_add(
        events, ct::ui::event_json(ct::ui::BindingEdit{"activation", ct::BindingAction::Toggle, 1,
                                                       ct::BindingMode::Hold})
                    .release());
    json_object_object_add(edited.get(), "events", events);
    host.current = edited.get();
    report(0x20100); // Editing during a press must not leave a pending action.
    const auto saved = app.options().effective_bindings();
    assert(saved.activation(ct::BindingAction::Toggle, 0) == ct::Activation::Press);
    assert(saved.activation(ct::BindingAction::Toggle, 1) == ct::Activation::CustomHold);
    host.current = event.get();
    report(0);
    report(0x20100);
    report(0);
    assert(operations("input_toggle") == 2);
    report(0x20000);
    for (int i = 0; i < 20; ++i)
        report(0x20100);
    assert(operations("input_toggle") == 2);
    report(0x100);
    assert(operations("input_toggle") == 3);
    report(0);
    report(0x80);
    assert(operations("input_toggle") == 4);
    report(0);
    report(0x10004);
    assert(count(host, "keyboard_request") == 1);
    report(0);
    report(0x10000);
    report(0);
    assert(count(host, "shortcut") == 1);
    app.close();
}

TEST(application, updates_pointer_angle_without_restart) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    current = j::parse(R"({"events":[{"op":"pointer_angle","degrees":-27}]})");
    host.current = current.get();
    app.step(true, true, {});
    app.step(true, true, {});
    assert(app.options().pointer_angle_deg == -27);
    assert(count(host, "track") == 1 && count(host, "save") == 2 && count(host, "options") == 1);
}

TEST(application, persists_trackpad_sensitivity_to_session_and_ui) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    current = j::parse("{}");
    auto events = json_object_new_array();
    json_object_array_add(events, ct::ui::event_json(ct::ui::TrackpadSensitivity{150}).release());
    json_object_object_add(current.get(), "events", events);
    host.current = current.get();
    app.step(true, true, {});
    app.step(true, true, {});
    assert(app.options().trackpad_sensitivity_percent == 150);
    assert(count(host, "track") == 1 && count(host, "save") == 2 && count(host, "options") == 1);
    for (const auto name : {"save", "options", "send"}) {
        bool forwarded = false;
        for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
            const auto row = j::item(host.trace.get(), i);
            if (j::string(j::item(row, 0)) != name)
                continue;
            if (auto percent = j::find(j::item(row, 1), "trackpad_sensitivity_percent"))
                forwarded |= j::integer(percent) == 150;
        }
        assert(forwarded);
    }
}

TEST(application, saves_popup_settings_without_restart) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    current = j::parse(R"({"events":[{"op":"popup_settings","popup_size":0,"popup_position":1}]})");
    host.current = current.get();
    app.step(true, true, {});
    app.step(true, true, {});
    assert(app.options().popup.size == ct::ui::PopupSize::Off &&
           app.options().popup.position == ct::ui::PopupPosition::Left);
    assert(count(host, "track") == 1 && count(host, "save") == 2 && count(host, "options") == 0);
}

TEST(application, resume_checkpoint_survives_sleep_and_disconnect) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    host.checkpoint = ct::TrackingResume{"HEADSET", "CONTROLLER", {0, 1, -.4}, {0, 1, 0}, {}};
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    assert(!host.requested_resume);
    host.now += .25;
    app.step(false, false, {});
    assert(j::encode(host.trace.get()).find("Waiting for Frame's head tracking") !=
           std::string::npos);
    host.now += 60;
    app.step(true, true, {});
    assert(host.requested_resume && host.requested_resume->led == host.checkpoint->led);
    app.step(true, false, {});
    app.step(false, false, {});
    app.step(true, true, {});
    assert(host.requested_resume && host.requested_resume->led == host.checkpoint->led);
    app.step(false, false, {});
    current = j::parse(R"({"events":[{"op":"action","action":"acquire"}]})");
    host.current = current.get();
    app.step(true, true, {});
    assert(!host.requested_resume);
}

TEST(application, screenshot_respects_shortcut_setting) {
    for (bool enabled : {false, true}) {
        Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Settings options;
        options.steam_shortcuts = enabled;
        ct::Application app(
            host, options, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        ct::ControllerInput input;
        for (uint32_t buttons : {0u, 0x10000u, 0x10200u, 0x10200u, 0x10000u, 0u}) {
            host.now += .01;
            input.received = host.now;
            input.report.buttons = buttons;
            app.step(true, true, {input});
        }
        assert(count(host, "shortcut") == unsigned(enabled));
        for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
            const auto row = j::item(host.trace.get(), i);
            if (j::string(j::item(row, 0)) == "shortcut")
                assert(j::string(j::item(row, 1)) == "screenshot");
        }
        assert(count(host, "keyboard_request") == 0);
        app.close();
    }
}

TEST(application, camera_shortcut_waits_for_acquisition) {
    class CameraHost final : public Host {
      public:
        std::optional<std::string> error;
        std::optional<std::string> camera_switch_error(bool enabled) override {
            auto result = std::exchange(error, std::nullopt);
            return enabled ? result : std::nullopt;
        }
    } host;
    auto current = j::parse("{}");
    host.current = current.get();
    host.acquisition_complete = false;
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    const auto step = [&](uint32_t buttons) {
        host.now += .05;
        ct::ControllerInput input;
        input.received = host.now;
        input.report.buttons = buttons;
        app.step(true, true, {input});
    };
    const auto attention = [&] {
        for (size_t i = j::array_size(host.trace.get()); i > 0; --i) {
            const auto row = j::item(host.trace.get(), i - 1);
            if (j::string(j::item(row, 0)) != "send")
                continue;
            const auto value = j::item(row, 1);
            if (j::string(j::field(value, "op")) == "status")
                return j::boolean(j::field(value, "status_attention"));
        }
        throw std::logic_error("status was not published");
    };
    constexpr uint32_t Camera = 0x10000 | ct::CameraSwitchButton;
    step(0);
    step(Camera);
    assert(count(host, "shortcut") == 0);
    host.acquisition_complete = true;
    step(Camera);
    assert(count(host, "shortcut") == 0);
    step(0);
    step(Camera);
    assert(count(host, "shortcut") == 1);

    host.error = "The passthrough camera did not switch.";
    host.now += .2;
    step(0);
    assert(attention());
    current = j::parse(R"({"events":[{"op":"action","action":"acquire"}]})");
    host.current = current.get();
    step(Camera);
    assert(count(host, "acquire") == 1 && count(host, "shortcut") == 1);

    current = j::parse(R"({"events":[{"op":"action","action":"steam_shortcuts"}]})");
    host.current = current.get();
    host.now += .2;
    step(0);
    assert(!app.options().steam_shortcuts && !attention());
}

TEST(application, pointer_activation_does_not_restart_tracking) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    for (bool enabled : {true, false, true}) {
        current = j::parse(std::string("{\"events\":[{\"op\":\"pointer_enabled\",\"enabled\":") +
                           (enabled ? "true" : "false") + "}]}");
        host.current = current.get();
        host.now += .01;
        ct::ControllerInput input;
        input.received = host.now;
        app.step(true, true, {input});
        assert(count(host, "track") == 1 && count(host, "close") == 0);
        bool observed = false;
        for (size_t i = j::array_size(host.trace.get()); i > 0; --i) {
            auto row = j::item(host.trace.get(), i - 1);
            if (j::string(j::item(row, 0)) != "controls")
                continue;
            assert(j::boolean(j::item(j::item(row, 1), 1)) == enabled);
            observed = true;
            break;
        }
        assert(observed);
    }
    app.close();
}

TEST(application, consumes_keyboard_chord_in_report_batch) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    ct::ControllerInput input;
    input.received = host.now;
    app.step(true, true, {input});
    std::vector<ct::ControllerInput> batch;
    for (uint32_t buttons : {0x10000u, 0x10004u, 0x10000u, 0u}) {
        input.received += .01;
        input.report.buttons = buttons;
        batch.push_back(input);
    }
    host.now = input.received;
    app.step(true, true, batch);
    assert(count(host, "keyboard_request") == 1 && count(host, "shortcut") == 0);
    app.close();
}

TEST(application, shortcut_runs_after_progress_failure) {
    Host host;
    auto current =
        j::parse(R"({"fail":{"progress":{"kind":"runtime","message":"animation unavailable"}}})");
    host.current = current.get();
    ct::Settings options;
    options.steam_shortcuts = true;
    ct::Application app(
        host, options, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    ct::ControllerInput input;
    input.received = host.now;
    app.step(true, true, {input});
    input.report.buttons = 0x10000;
    for (int i = 0; i < 13; ++i) {
        host.now += .1;
        input.received = host.now;
        app.step(true, true, {input});
    }
    input.report.buttons = 0;
    host.now += .1;
    input.received = host.now;
    app.step(true, true, {input});
    assert(count(host, "progress") == 1);
    assert(count(host, "shortcut") == 1);
    assert(count(host, "track") == 1);
    bool problem_displayed = false;
    for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
        auto row = j::item(host.trace.get(), i);
        if (j::string(j::item(row, 0)) != "send")
            continue;
        auto value = j::item(row, 1);
        if (j::string(j::field(value, "op")) == "status") {
            const auto text = j::string(j::field(value, "message"));
            problem_displayed |= text.find("Shortcut animation unavailable") != std::string::npos;
        }
    }
    assert(problem_displayed);
    assert(count(host, "controls") > 0);
    app.close();
}

TEST(application, reports_tracking_failure_in_status) {
    Host host;
    auto current = j::parse(R"({"fail":{"track":{"kind":"runtime","message":"camera offline"}}})");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    bool problem_displayed = false;
    for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
        auto row = j::item(host.trace.get(), i);
        if (j::string(j::item(row, 0)) != "send")
            continue;
        auto value = j::item(row, 1);
        if (j::string(j::field(value, "op")) == "status") {
            const auto text = j::string(j::field(value, "message"));
            problem_displayed |= text.find("camera offline") != std::string::npos;
        }
    }
    assert(problem_displayed);
    app.close();
}

TEST(application, validates_events_and_classifies_retry_errors) {
    assert(ct::retryable(ct::ConnectionError("disconnected")));
    assert(ct::retryable(ct::TimeoutError("late")));
    assert(ct::retryable(std::system_error(EIO, std::generic_category())));
    for (auto message : {"Headset asleep", "Camera worker stopped.", "Controller IMU stopped."})
        assert(ct::retryable(std::runtime_error(message)));
    assert(!ct::retryable(std::runtime_error("invalid camera calibration")));
    assert(!ct::retryable(std::invalid_argument("malformed input")));
    for (
        const auto event :
        {R"({"op":"pointer_enabled","enabled":1})",
         R"({"op":"pointer_enabled","enabled":true,"extra":true})",
         R"({"op":"pointer_enabled"})",
         R"({"op":"pointer_angle","degrees":31})",
         R"({"op":"pointer_angle","degrees":-12.5})",
         R"({"op":"pointer_angle","degrees":0,"extra":null})",
         R"({"op":"trackpad_sensitivity","percent":49})",
         R"({"op":"trackpad_sensitivity","percent":155})",
         R"({"op":"trackpad_sensitivity","percent":150.5})",
         R"({"op":"popup_settings","popup_size":4,"popup_position":0})",
         R"({"op":"popup_settings","popup_size":2,"popup_position":-1})",
         R"({"op":"popup_settings","popup_size":null,"popup_position":0})",
         R"({"op":"popup_settings","popup_size":1.5,"popup_position":0})",
         R"({"op":"popup_settings","popup_size":0})",
         R"({"op":"keyboard_state","time":1100,"visible":true,"gaze_valid":false,"gaze_on_keyboard":true})",
         R"({"op":"keyboard_state","time":1100.021,"visible":true,"gaze_valid":true,"gaze_on_keyboard":true})",
         R"({"op":"keyboard_state","time":1100,"visible":1,"gaze_valid":true,"gaze_on_keyboard":true})",
         R"({"op":"keyboard_state","time":1100,"visible":true,"gaze_valid":true})",
         R"({"op":"binding_edit","kind":"activation","action":"select","slot":0,"mode":"double_tap"})",
         R"({"op":"binding_edit","kind":"activation","action":"realign","slot":0,"mode":"invalid"})",
         R"({"op":"origin_changed","transform":[1,0]})"})
        event_boundary(event);
}

TEST(application, repeated_connect_sleep_wake_and_stop) {
    for (unsigned cycle = 0; cycle < 5; ++cycle) {
        Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, false, {});
        assert(count(host, "track") == 0 && app.cadence() == .02);
        app.step(true, true, {});
        assert(count(host, "track") == 1 && app.cadence() == .004);
        app.step(false, true, {});
        assert(count(host, "close") == 1 && app.cadence() == .02);
        app.step(true, true, {});
        assert(count(host, "track") == 2);
        app.show_settings();
        app.step(true, true, {});
        app.stop();
        const auto records = j::array_size(host.trace.get());
        app.step(true, true, {});
        assert(j::array_size(host.trace.get()) == records);
        app.close();
        app.close();
        assert(count(host, "close") == 2);
    }
}

TEST(application, recovers_and_closes_after_session_errors) {
    Host host;
    auto current = j::parse("{}");
    host.current = current.get();
    ct::Application app(host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
    app.step(true, true, {});
    rejects([&] { app.step(true, true, std::vector<ct::ControllerInput>(257)); });
    current = j::parse(
        R"({"fail":{"step":{"kind":"connection","message":"input lost"},"close":{"kind":"runtime","message":"restore failed"}}})");
    host.current = current.get();
    app.step(true, true, {});
    assert(count(host, "close") == 1 && count(host, "track") == 1);
    current = j::parse("{}");
    host.current = current.get();
    host.now += 4.99;
    app.step(true, true, {});
    assert(count(host, "track") == 1);
    host.now += .02;
    app.step(true, true, {});
    assert(count(host, "track") == 2);
    current = j::parse(R"({"fail":{"step":{"kind":"camera_disconnected","message":""}}})");
    host.current = current.get();
    app.step(true, true, {});
    assert(count(host, "close") == 2);
    current = j::parse("{}");
    host.current = current.get();
    app.step(true, true, {});
    assert(count(host, "track") == 3);
    current = j::parse(
        R"({"fail":{"step":{"kind":"camera_disconnected","message":""},"close":{"kind":"runtime","message":"restore failed"}}})");
    host.current = current.get();
    app.step(true, true, {});
    app.step(true, true, {});
    assert(count(host, "track") == 3 && count(host, "close") == 3);
    app.close();
    assert(count(host, "close") == 3);
}

TEST(application, startup_foreground_controls_and_status) {
    for (bool enabled : {false, true}) {
        ct::Settings settings;
        settings.tracking_enabled = enabled;
        Scenario scenario(settings, false);
        scenario.app.step(true, false, {});
        auto status = scenario.last("send", "status");
        CHECK(!j::boolean(j::field(status, "gamepad_connected")));
        CHECK_EQ(j::boolean(j::field(status, "enabled")), enabled);
        CHECK(!j::boolean(j::field(scenario.last("send", "tracking_feedback"), "active")));
        CHECK_EQ(j::string(j::field(status, "message")),
                 enabled ? "Waiting for gamepad. Connect it to Frame by Bluetooth."
                         : "Tracking disabled.");
        scenario.last("send", "show_settings");
        scenario.last("send", "app_info");
        CHECK_EQ(count(scenario.host, "track"), 0u);
        CHECK_EQ(scenario.app.cadence(), .02);

        scenario.report(0x20, .21);
        const auto controls = scenario.last("send", "controls");
        CHECK_EQ(j::integer(j::field(controls, "buttons")), 0x20);
        CHECK_NEAR(j::number(j::field(controls, "time")), scenario.host.now + 1000, 1e-10);
        if (enabled) {
            const auto pose = scenario.last("send", "native_pose");
            CHECK_EQ(j::number(j::field(pose, "time")), 1099.99);
            CHECK_EQ(j::number(j::field(pose, "position_time")), 1100.);
            CHECK_EQ(j::number(j::field(pose, "orientation_time")), 1100.);
            const ct::Vector3 position{0, 0, -.4};
            CHECK_EQ(j::numbers<3>(j::field(pose, "position")), position);
        }
        CHECK_EQ(count(scenario.host, "track"), unsigned(enabled));
        scenario.action("quit");
        CHECK(!scenario.app.running());
        scenario.app.close();
        CHECK_EQ(count(scenario.host, "close"), unsigned(enabled));
    }
}

TEST(application, settings_actions_reach_the_running_session) {
    ct::Settings settings;
    settings.smoothing_ms = 40;
    Scenario scenario(settings);
    scenario.app.step(true, true, {});
    scenario.action("input_toggle");
    scenario.last("send", "input_toggle");
    scenario.action("autostart");
    CHECK(!scenario.app.options().autostart && count(scenario.host, "autostart") == 2);
    scenario.action("pinned");
    scenario.action("steam_shortcuts");
    scenario.action("automatic_updates");
    CHECK(!scenario.app.options().pinned && !scenario.app.options().steam_shortcuts &&
          !scenario.app.options().automatic_updates);
    scenario.action("brightness_down");
    CHECK_EQ(scenario.app.options().brightness, 90);
    scenario.action("brightness_up");
    scenario.action("smoothing_down");
    CHECK_EQ(scenario.app.options().smoothing_ms, 30);
    scenario.action("smoothing_up");
    CHECK(scenario.app.options().brightness == 100 && scenario.app.options().smoothing_ms == 40);
    CHECK_EQ(count(scenario.host, "options"), 4u);
    scenario.action("recenter");
    scenario.action("acquire");
    CHECK(count(scenario.host, "recenter") == 1 && count(scenario.host, "acquire") == 1);
    scenario.action("toggle");
    CHECK(count(scenario.host, "close") == 1 && !scenario.app.options().tracking_enabled);
    scenario.last("send", "hide");
    scenario.last("send", "input_off");
    scenario.action("toggle");
    CHECK(count(scenario.host, "track") == 2 && scenario.app.options().tracking_enabled);
    CHECK_EQ(count(scenario.host, "save"), 11u);
}

TEST(application, startup_retry_and_input_release_on_session_failure) {
    for (const auto kind : {"connection", "runtime"}) {
        Scenario scenario;
        scenario.events(R"({"fail":{"track":{"message":"startup not ready","kind":")" +
                        std::string(kind) + R"("}}})");
        scenario.app.step(true, true, {});
        CHECK_EQ(count(scenario.host, "track"), 1u);
        const auto feedback = scenario.last("send", "tracking_feedback");
        CHECK_EQ(j::string(j::field(feedback, "state")), "error");
        CHECK_EQ(j::string(j::field(scenario.last("send", "status"), "message")),
                 "startup not ready");
        scenario.events("{}");
        scenario.host.now += std::string_view(kind) == "connection" ? 4.99 : 14.99;
        scenario.app.step(true, true, {});
        CHECK_EQ(count(scenario.host, "track"), 1u);
        scenario.host.now += .02;
        scenario.app.step(true, true, {});
        CHECK_EQ(count(scenario.host, "track"), 2u);
        scenario.events(R"({"events":[{"op":"pointer_enabled","enabled":true}]})");
        scenario.report(0);
        CHECK(j::boolean(j::item(scenario.last("controls"), 1)));
        scenario.events(
            R"({"fail":{"step":{"kind":"connection","message":"tracking disconnected"}}})");
        scenario.report(0x80);
        CHECK_EQ(count(scenario.host, "close"), 1u);
        scenario.last("send", "input_off");
        scenario.events("{}");
        scenario.report(0, 5.01);
        CHECK(!j::boolean(j::item(scenario.last("controls"), 1)));
        CHECK_EQ(count(scenario.host, "track"), 3u);
    }
    for (const bool restart : {false, true}) {
        Scenario scenario;
        scenario.report(0);
        scenario.events(
            restart
                ? R"({"events":[{"op":"action","action":"acquire"}],"fail":{"acquire":{"kind":"connection","message":"native restart failed"}}})"
                : R"({"events":[{"op":"action","action":"toggle"}],"fail":{"close":{"kind":"runtime","message":"HID restore failed"}}})");
        scenario.report(0, .21);
        CHECK_EQ(count(scenario.host, "acquire"), unsigned(restart));
        CHECK_EQ(count(scenario.host, "close"), 1u);
        CHECK(j::boolean(j::field(scenario.last("send", "status"), "status_attention")));
        CHECK_EQ(j::string(scenario.last("log")),
                 restart ? "native restart failed" : "HID restore failed");
        scenario.events("{}");
        scenario.app.close();
        CHECK_EQ(count(scenario.host, "close"), 1u);
    }
}

TEST(application, pointer_capture_rejects_reserved_steam_and_recovers) {
    Scenario scenario;
    constexpr auto capture =
        R"({"events":[{"op":"binding_edit","kind":"capture","action":"ui_control","slot":0}]})";
    scenario.events(capture);
    scenario.report(0);
    scenario.events("{}");
    scenario.report(0x10000);
    scenario.report(0);
    const auto rejected = scenario.last("send", "status");
    CHECK_EQ(j::string(j::field(rejected, "binding_message")),
             "Reserved button. Choose a different binding.");
    CHECK_EQ(scenario.app.options().pointer_buttons, 0x80u);
    scenario.action("steam_shortcuts");
    scenario.events(capture);
    scenario.report(0);
    scenario.events("{}");
    scenario.report(0x20000);
    scenario.report(0);
    CHECK_EQ(scenario.app.options().pointer_buttons, 0x20000u);
    scenario.action("steam_shortcuts");
    CHECK(scenario.app.options().steam_shortcuts);
}

TEST(application, typing_suspends_pointer_and_publishes_health) {
    Scenario scenario;
    scenario.events(
        R"({"events":[{"op":"keyboard_state","time":1100,"visible":true,"gaze_valid":true,"gaze_on_keyboard":true},{"op":"pointer_enabled","enabled":true}]})");
    scenario.report(0);
    scenario.events(R"({"keyboard_health":"recovering"})");
    scenario.report(0x00200000, .21 - .03);
    CHECK(j::boolean(j::field(scenario.last("send", "keyboard_typing"), "active")));
    CHECK(!j::boolean(j::item(scenario.last("controls"), 1)));
    CHECK(j::boolean(j::item(scenario.last("controls"), 2)));
    scenario.report(0);
    scenario.report(0, .19);
    CHECK(j::boolean(j::field(scenario.last("send", "status"), "status_attention")));
    scenario.report(0, .02);
    CHECK(!j::boolean(j::field(scenario.last("send", "keyboard_typing"), "active")));
    CHECK(j::boolean(j::item(scenario.last("controls"), 1)));
}

TEST(application, status_utf8_attention_and_origin_preserve_session) {
    Scenario scenario;
    std::string text;
    for (unsigned i = 0; i < 239; ++i)
        text += "ä";
    scenario.events("{\"status\":\"" + text + ";\xe2\x80\x94" +
                    "\",\"input_error\":\"input unavailable\"}");
    scenario.report(0);
    auto status = scenario.last("send", "status");
    CHECK_EQ(j::string(j::field(status, "message")), text + ".");
    CHECK(j::boolean(j::field(status, "status_attention")));
    auto previous_controls = j::Value(json_object_get(scenario.last("send", "controls")));
    scenario.events(
        R"({"events":[{"op":"origin_changed","transform":[1,0,0,1,0,1,0,0,0,0,1,0]}]})");
    scenario.app.show_settings();
    scenario.host.now += .3;
    scenario.app.step(true, true, {});
    scenario.last("send", "show_settings");
    CHECK_EQ(count(scenario.host, "track"), 1u);
    CHECK_EQ(count(scenario.host, "close"), 0u);
    CHECK(scenario.last("send", "controls") == previous_controls.get());
    status = scenario.last("send", "status");
    CHECK(!j::boolean(j::field(status, "status_attention")));
}
