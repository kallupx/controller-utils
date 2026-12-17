#include "app_replay.h"
#include "controller/reader.h"
#include "platform/linux/error.h"
#include "ui/messages.h"
#include <cassert>
#include <iostream>

namespace {
namespace j = ct::json;
size_t count(const app_replay::Host &host, const char *kind) {
    size_t result = 0;
    for (size_t i = 0; i < j::array_size(host.trace.get()); ++i)
        result += j::string(j::item(j::item(host.trace.get(), i), 1)) == kind;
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
    app_replay::Host host;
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
int main() {
    {
        class RoutedHost final : public app_replay::Host {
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
                if (j::string(j::item(row, 1)) == "send" &&
                    j::string(j::field(j::item(row, 2), "op")) == op)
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
            events, ct::ui::event_json(ct::ui::BindingEdit{"activation", ct::BindingAction::Toggle,
                                                           1, ct::BindingMode::Hold})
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
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, true, {});
        current = j::parse(R"({"events":[{"op":"pointer_angle","degrees":-27}]})");
        host.current = current.get();
        app.step(true, true, {});
        app.step(true, true, {});
        assert(app.options().pointer_angle_deg == -27);
        assert(count(host, "track") == 1 && count(host, "save") == 2 &&
               count(host, "options") == 1);
    }
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, true, {});
        current = j::parse("{}");
        auto events = json_object_new_array();
        json_object_array_add(events,
                              ct::ui::event_json(ct::ui::TrackpadSensitivity{150}).release());
        json_object_object_add(current.get(), "events", events);
        host.current = current.get();
        app.step(true, true, {});
        app.step(true, true, {});
        assert(app.options().trackpad_sensitivity_percent == 150);
        assert(count(host, "track") == 1 && count(host, "save") == 2 &&
               count(host, "options") == 1);
        for (const auto name : {"save", "options", "send"}) {
            bool forwarded = false;
            for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
                const auto row = j::item(host.trace.get(), i);
                if (j::string(j::item(row, 1)) != name)
                    continue;
                if (auto percent = j::find(j::item(row, 2), "trackpad_sensitivity_percent"))
                    forwarded |= j::integer(percent) == 150;
            }
            assert(forwarded);
        }
    }
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, true, {});
        current = j::parse("{}");
        auto events = json_object_new_array();
        json_object_array_add(events,
                              ct::ui::event_json(ct::ui::HoldDurations{500, 1500}).release());
        json_object_object_add(current.get(), "events", events);
        host.current = current.get();
        app.step(true, true, {});
        app.step(true, true, {});
        assert(app.options().short_hold_ms == 500 && app.options().long_hold_ms == 1500);
        assert(count(host, "track") == 1 && count(host, "save") == 2 &&
               count(host, "options") == 1);
        for (const auto name : {"save", "options", "send"}) {
            bool forwarded = false;
            for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
                const auto row = j::item(host.trace.get(), i);
                if (j::string(j::item(row, 1)) != name)
                    continue;
                const auto value = j::item(row, 2);
                auto short_hold = j::find(value, "short_hold_ms");
                auto long_hold = j::find(value, "long_hold_ms");
                forwarded |= short_hold && long_hold && j::integer(short_hold) == 500 &&
                             j::integer(long_hold) == 1500;
            }
            assert(forwarded);
        }
        json_object_array_add(events,
                              ct::ui::event_json(ct::ui::HoldDurations{500, 1500}).release());
        host.current = current.get();
        app.step(true, true, {});
        assert(app.options().short_hold_ms == 500 && app.options().long_hold_ms == 1500 &&
               count(host, "save") == 2 && count(host, "options") == 1);
    }
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, true, {});
        current =
            j::parse(R"({"events":[{"op":"popup_settings","popup_size":0,"popup_position":1}]})");
        host.current = current.get();
        app.step(true, true, {});
        app.step(true, true, {});
        assert(app.options().popup.size == ct::ui::PopupSize::Off &&
               app.options().popup.position == ct::ui::PopupPosition::Left);
        assert(count(host, "track") == 1 && count(host, "save") == 2 &&
               count(host, "options") == 0);
    }
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        host.checkpoint = ct::TrackingResume{"HEADSET", "CONTROLLER", {0, 1, -.4}, {0, 1, 0}, {}};
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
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
    for (bool enabled : {false, true}) {
        app_replay::Host host;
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
            if (j::string(j::item(row, 1)) == "shortcut")
                assert(j::string(j::item(row, 2)) == "screenshot");
        }
        assert(count(host, "keyboard_request") == 0);
        app.close();
    }
    {
        class CameraHost final : public app_replay::Host {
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
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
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
                if (j::string(j::item(row, 1)) != "send")
                    continue;
                const auto value = j::item(row, 2);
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
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        for (bool enabled : {true, false, true}) {
            current =
                j::parse(std::string("{\"events\":[{\"op\":\"pointer_enabled\",\"enabled\":") +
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
                if (j::string(j::item(row, 1)) != "controls")
                    continue;
                assert(j::boolean(j::item(j::item(row, 2), 1)) == enabled);
                observed = true;
                break;
            }
            assert(observed);
        }
        app.close();
    }
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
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
    {
        app_replay::Host host;
        auto current = j::parse(
            R"({"fail":{"progress":{"kind":"runtime","message":"animation unavailable"}}})");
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
            if (j::string(j::item(row, 1)) != "send")
                continue;
            auto value = j::item(row, 2);
            if (j::string(j::field(value, "op")) == "status") {
                const auto text = j::string(j::field(value, "message"));
                problem_displayed |=
                    text.find("Shortcut animation unavailable") != std::string::npos;
            }
        }
        assert(problem_displayed);
        assert(count(host, "controls") > 0);
        app.close();
    }
    {
        app_replay::Host host;
        auto current =
            j::parse(R"({"fail":{"track":{"kind":"runtime","message":"camera offline"}}})");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
        app.step(true, true, {});
        bool problem_displayed = false;
        for (size_t i = 0; i < j::array_size(host.trace.get()); ++i) {
            auto row = j::item(host.trace.get(), i);
            if (j::string(j::item(row, 1)) != "send")
                continue;
            auto value = j::item(row, 2);
            if (j::string(j::field(value, "op")) == "status") {
                const auto text = j::string(j::field(value, "message"));
                problem_displayed |= text.find("camera offline") != std::string::npos;
            }
        }
        assert(problem_displayed);
        app.close();
    }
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
         R"({"op":"hold_durations","short_hold_ms":500})",
         R"({"op":"hold_durations","short_hold_ms":500,"long_hold_ms":1500,"extra":true})",
         R"({"op":"hold_durations","short_hold_ms":150,"long_hold_ms":1500})",
         R"({"op":"hold_durations","short_hold_ms":500,"long_hold_ms":1550})",
         R"({"op":"hold_durations","short_hold_ms":500.5,"long_hold_ms":1500})",
         R"({"op":"hold_durations","short_hold_ms":1500,"long_hold_ms":1500})",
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
    for (unsigned cycle = 0; cycle < 100; ++cycle) {
        app_replay::Host host;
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
    {
        app_replay::Host host;
        auto current = j::parse("{}");
        host.current = current.get();
        ct::Application app(
            host, {}, true, [&] { return host.now; }, [&] { return host.now + 1000; });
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
    std::cout << "application: event boundaries, failure cleanup, retries and 100 lifecycle cycles "
                 "passed\n";
}
