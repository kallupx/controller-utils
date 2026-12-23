#include "test_harness.h"
#include "app/settings.h"
#include "controller/report.h"
#include "controller/sensor_clock.h"
#include "interaction/gestures.h"
#include "platform/json.h"
#include "steamvr/codec.h"
#include "steamvr/optical_socket.h"
#include "tracking/acquisition.h"
#include "tracking/math.h"
#include "tracking/position.h"
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>

TEST(native_core, behavior) {
    using namespace ct;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    static_assert(ButtonMask == 0x0ccfffff);
    CHECK_THROWS(std::invalid_argument, decode_report(nullptr, 0));
    for (const auto &[setting, value] : {std::pair{0x24, 101}, {0x30, 1}, {0x124, 0}})
        CHECK_THROWS(std::invalid_argument, setting_report(setting, value));
    for (const auto &[setting, value] : {std::pair{0x24, 100}, {0x30, 0x18}})
        CHECK_EQ(setting_report(setting, value)[4], value);
    const Quaternion identity{1, 0, 0, 0};
    for (const auto &[q, omega, dt] : {std::tuple{identity, Vector3{}, nan},
                                       {{nan, 0, 0, 0}, {}, .01},
                                       {identity, {infinity, 0, 0}, .01}})
        CHECK_THROWS(std::invalid_argument, integrate(q, omega, dt));
    PoseHistory history;
    CHECK_THROWS(std::invalid_argument, history.at(infinity));
    CHECK_THROWS(std::invalid_argument, history.add(nan, std::nullopt));
    CHECK_THROWS(std::invalid_argument, KeyboardMode{}.observe({nan, true, true, true}, 1));
    CHECK_THROWS(std::invalid_argument, KeyboardMode{}.observe({1, false, true, true}, 1));
    InertialPosition position;
    CHECK_THROWS(std::invalid_argument, position.sample(1, {100, 0, 0}, 0));
    CHECK_THROWS(std::invalid_argument, position.sample(1, {}, nan));
    CHECK_THROWS(std::invalid_argument, position.observe(1, {nan, 0, 0}, 1));
    CHECK_THROWS(std::invalid_argument, json::parse("{\"valid\":true}junk"));
    CHECK_THROWS(std::invalid_argument,
                 json::parse(std::string("{\"text\":\"") + char(0xff) + "\"}"));
    CHECK_THROWS(std::invalid_argument, json::parse("{}", 1));
    auto json_value = json::parse("{\"number\":true,\"flag\":1}");
    CHECK_THROWS(std::invalid_argument, json::number(json::field(json_value.get(), "number")));
    CHECK_THROWS(std::invalid_argument, json::boolean(json::field(json_value.get(), "flag")));
    CHECK_THROWS(std::invalid_argument, json::field(json_value.get(), "missing"));
    CHECK(json::encode(json_value.get()) == R"({"number":true,"flag":1})");
    CHECK_THROWS(std::invalid_argument, json::encode(json_value.get(), 1));
    json_object_object_add(json_value.get(), "number", json_object_new_double(infinity));
    CHECK_THROWS(std::invalid_argument, json::encode(json_value.get()));
    auto nested = json::parse("[]");
    auto parent = nested.get();
    for (unsigned i = 0; i < 65; ++i) {
        auto child = json_object_new_array();
        json_object_array_add(parent, child);
        parent = child;
    }
    CHECK_THROWS(std::invalid_argument, json::encode(nested.get()));
    auto old_settings = json::parse(R"({"brightness":90,"smoothing_ms":25})");
    auto settings = Settings::from_json(old_settings.get());
    CHECK(settings.pointer_angle_deg == -12 && settings.brightness == 90 &&
          settings.smoothing_ms == 25);
    CHECK(settings.popup.size == ui::PopupSize::Minimal &&
          settings.popup.position == ui::PopupPosition::Right);
    CHECK(!(settings.popup != Settings{}.popup));
    for (const auto size : {ui::PopupSize::Off, ui::PopupSize::Minimal, ui::PopupSize::Medium,
                            ui::PopupSize::Large}) {
        for (const auto position :
             {ui::PopupPosition::Center, ui::PopupPosition::Left, ui::PopupPosition::Right}) {
            settings.popup = {size, position};
            CHECK(!(Settings::from_json(settings.to_json().get()).popup != settings.popup));
        }
    }
    auto size_only = json::parse(R"({"brightness":90,"smoothing_ms":25,"popup_size":0})");
    auto position_only = json::parse(R"({"brightness":90,"smoothing_ms":25,"popup_position":0})");
    const auto size_setting = Settings::from_json(size_only.get()).popup;
    const auto position_setting = Settings::from_json(position_only.get()).popup;
    CHECK(size_setting.size == ui::PopupSize::Off &&
          size_setting.position == ui::PopupPosition::Right);
    CHECK(position_setting.position == ui::PopupPosition::Center &&
          position_setting.size == ui::PopupSize::Minimal);
    for (const int degrees : {MinPointerAngle, 0, MaxPointerAngle}) {
        settings.pointer_angle_deg = degrees;
        CHECK(Settings::from_json(settings.to_json().get()).pointer_angle_deg == degrees);
    }
    for (const auto value : {"null", "1.5", "\"12\"", "-31", "31"}) {
        auto invalid =
            json::parse(std::string(R"({"brightness":90,"smoothing_ms":25,"pointer_angle_deg":)") +
                        value + "}");
        CHECK_THROWS(std::invalid_argument, Settings::from_json(invalid.get()));
    }
    CHECK(settings.short_hold_ms == 1000 && settings.long_hold_ms == 5000);
    CHECK(!json::find(settings.to_json().get(), "short_hold_ms") &&
          !json::find(settings.to_json().get(), "long_hold_ms"));
    auto custom_holds = json::parse(
        R"({"brightness":90,"smoothing_ms":25,"short_hold_ms":500,"long_hold_ms":1500})");
    auto custom_settings = Settings::from_json(custom_holds.get());
    CHECK(custom_settings.short_hold_ms == 500 && custom_settings.long_hold_ms == 1500);
    CHECK(custom_settings.hold_timings().short_seconds() == .5 &&
          custom_settings.hold_timings().long_seconds() == 1.5);
    auto round_trip = Settings::from_json(custom_settings.to_json().get());
    CHECK(round_trip.short_hold_ms == 500 && round_trip.long_hold_ms == 1500);
    for (const auto value : {"null", "1.5", "\"500\"", "150", "250", "2100", "-500"}) {
        auto invalid =
            json::parse(std::string(R"({"brightness":90,"smoothing_ms":25,"short_hold_ms":)") +
                        value + R"(,"long_hold_ms":1500})");
        CHECK_THROWS(std::invalid_argument, Settings::from_json(invalid.get()));
    }
    for (const auto value : {"null", "1.5", "\"1500\"", "400", "550", "10500"}) {
        auto invalid = json::parse(
            std::string(
                R"({"brightness":90,"smoothing_ms":25,"short_hold_ms":500,"long_hold_ms":)") +
            value + "}");
        CHECK_THROWS(std::invalid_argument, Settings::from_json(invalid.get()));
    }
    for (const auto holds : {R"("short_hold_ms":1500,"long_hold_ms":1500)",
                             R"("short_hold_ms":2000,"long_hold_ms":1500)",
                             R"("short_hold_ms":1000,"long_hold_ms":500)"}) {
        auto invalid =
            json::parse(std::string(R"({"brightness":90,"smoothing_ms":25,)") + holds + "}");
        CHECK_THROWS(std::invalid_argument, Settings::from_json(invalid.get()));
    }
    CHECK_THROWS(std::invalid_argument, bridge_input(0, 1, std::nullopt, {}, false));
    auto input = bridge_input(10, 10.1, std::nullopt, {}, false);
    CHECK(wire::app_input(input, 10.1, 0, 10));
    CHECK(input.pointer_angle_deg == DefaultPointerAngle);
    optical::Packet packet;
    packet.version = 1;
    packet.input.pointer_angle_deg = 1;
    constexpr size_t legacy_size = 24 + sizeof(wire::AppInput);
    CHECK(!packet.read_header(legacy_size));
    packet.input.pointer_angle_deg = 0;
    CHECK(packet.read_header(legacy_size) &&
          packet.input.pointer_angle_deg == DefaultPointerAngle &&
          packet.trackpad_sensitivity_percent == 100);
    packet.version = optical::Packet::PointerAngleVersion;
    packet.input.pointer_angle_deg = 0;
    CHECK(packet.read_header(legacy_size) && packet.input.pointer_angle_deg == 0 &&
          packet.trackpad_sensitivity_percent == 100);
    packet.version = optical::Packet::Version;
    packet.trackpad_sensitivity_percent = 200;
    CHECK(!packet.read_header(legacy_size) && packet.read_header(sizeof(packet)));
    packet.trackpad_sensitivity_percent = 151;
    CHECK(!packet.read_header(sizeof(packet)));
    InputControls confirmed;
    confirmed.activate = false;
    input = bridge_input(10, 10.1, std::nullopt, confirmed, true);
    CHECK(wire::app_input(input, 10.1, 0, 10));
    CHECK(input.flags == 5);
    for (auto flags : {4u, 8u}) {
        input.flags = flags;
        CHECK(!wire::app_input(input, 10.1, 0, 10));
    }
    input.flags = 3u | wire::TouchpadCursor;
    input.pose_time = input.time;
    CHECK(!wire::app_input(input, 10.1, 0, 10));
    input.buttons = 16u;
    CHECK(wire::app_input(input, 10.1, 0, 10));
    input.pointer_angle_deg = MaxPointerAngle + 1;
    CHECK(!wire::app_input(input, 10.1, 0, 10));
    for (int i = 0; i < 600; ++i) {
        const double time = 10 + i * .01;
        position.sample(time, {}, 0);
        if (i > 6 && i % 3 == 0)
            position.observe(time - .02, {0, 0, -.4}, time);
    }
    CHECK(position.history.size() <= 512 && position.observations.size() <= 24);
    CHECK(distance(*position.value(15.99), {0, 0, -.4}) < 1e-9);
}

TEST(settings, saved_defaults_legacy_binding_and_invalid_fields) {
    using namespace ct;
    const auto parse = [](const std::string &text) {
        return Settings::from_json(json::parse(text).get());
    };
    const auto defaults = parse(R"({"brightness":100,"smoothing_ms":40})");
    CHECK_EQ(
        json::encode(defaults.to_json().get()),
        R"({"brightness":100,"smoothing_ms":40,"pointer_angle_deg":-12,"tracking_enabled":true,"autostart":true,"pinned":true,"pointer_buttons":128,"steam_shortcuts":true})");
    const auto legacy = parse(
        R"({"brightness":0,"smoothing_ms":150,"tracking_enabled":false,"autostart":false,"pinned":false,"pointer_buttons":131200,"steam_shortcuts":false,"automatic_updates":false})");
    CHECK(legacy.brightness == 0 && legacy.smoothing_ms == 150 && !legacy.tracking_enabled &&
          !legacy.autostart && !legacy.pinned && !legacy.steam_shortcuts &&
          !legacy.automatic_updates);
    CHECK_EQ(legacy.bindings[BindingAction::Toggle][0], 131200u);
    const auto saved = legacy.to_json();
    CHECK_EQ(json::integer(json::field(saved.get(), "pointer_buttons")), 131200);
    CHECK(!json::find(saved.get(), "bindings"));
    CHECK_EQ(parse(R"({"brightness":100,"smoothing_ms":40,"pointer_buttons":1000})")
                 .bindings[BindingAction::Toggle][0],
             1000u);
    for (auto invalid : {"[]", "null", "{}", R"({"brightness":100})", R"({"smoothing_ms":40})",
                         R"({"brightness":100,"smoothing_ms":40,"extra":1})"})
        CHECK_THROWS(std::invalid_argument, parse(invalid));
    for (auto field : {"brightness", "smoothing_ms", "tracking_enabled", "autostart", "pinned",
                       "pointer_buttons", "steam_shortcuts", "automatic_updates"}) {
        const auto invalid = [&](const char *value) {
            auto object = defaults.to_json();
            const auto field_value = json::parse(std::string("{\"value\":") + value + "}");
            json_object_object_add(object.get(), field,
                                   json_object_get(json::field(field_value.get(), "value")));
            CHECK_THROWS(std::invalid_argument, Settings::from_json(object.get()));
        };
        for (auto value : {"null", "[]", "{}", "\"invalid\"", "-1", "0.0"})
            invalid(value);
        if (std::string_view(field) == "pointer_buttons") {
            for (auto value : {"true", "false", "0", "2097152"})
                invalid(value);
        } else if (std::string_view(field) == "brightness" ||
                   std::string_view(field) == "smoothing_ms") {
            for (auto value : {"true", "false", "1000"})
                invalid(value);
        } else {
            for (auto value : {"0", "1000"})
                invalid(value);
        }
    }
}

TEST(native_core, all_bridge_input_fields_and_wire_layout) {
    using namespace ct;
    InputControls controls;
    controls.trigger = .8;
    controls.grip = .1;
    controls.stick_x = -.5;
    controls.stick_y = .25;
    controls.pad_x = .2;
    controls.pad_y = -.2;
    controls.scroll_x = -.3;
    controls.scroll_y = .1;
    controls.bumper = controls.stick_touch = controls.pad_touch = controls.scroll_click = true;
    const std::optional<BodyPoseMessage> pose{
        BodyPoseMessage{10.05, 0, {.1, .2, -.4}, 0, {1, 0, 0, 0}}};
    for (bool enabled : {false, true}) {
        for (bool posed : {false, true}) {
            const auto packet =
                bridge_input(10, 10.1, posed ? pose : std::nullopt, controls, enabled);
            CHECK_EQ(packet.flags, unsigned(enabled) | (posed ? 2u : 0u));
            CHECK_EQ(packet.buttons, 0x96u);
            CHECK_EQ(packet.id, 16u);
            CHECK_EQ(packet.session_start, 10.);
            CHECK_EQ(packet.time, 10.1);
            CHECK_EQ(packet.pose_time, posed ? 10.05 : 0.);
            const Quaternion orientation{1, 0, 0, 0};
            const Vector3 position = posed ? pose->position : Vector3{};
            CHECK(std::equal(std::begin(packet.orientation), std::end(packet.orientation),
                             orientation.begin()));
            CHECK(std::equal(std::begin(packet.position), std::end(packet.position),
                             position.begin()));
            CHECK(packet.trigger == .8f && packet.grip == .1f && packet.stick_x == -.5f &&
                  packet.stick_y == .25f && packet.pad_x == .2f && packet.pad_y == -.2f &&
                  packet.scroll_x == -.3f && packet.scroll_y == .1f);
            CHECK_EQ(packet.pointer_angle_deg, -12);
            CHECK_EQ(sizeof(packet), 128u);
            CHECK_EQ(offsetof(wire::AppInput, buttons), 120u);
            if (enabled && posed) {
                const char expected[] =
                    "\x10\x00\x00\x00\x03\x00\x00\x00\x00\x00\x00\x00\x00\x00\x24\x40"
                    "\x33\x33\x33\x33\x33\x33\x24\x40\x9a\x99\x99\x99\x99\x19\x24\x40"
                    "\x00\x00\x00\x00\x00\x00\xf0\x3f\x00\x00\x00\x00\x00\x00\x00\x00"
                    "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
                    "\x9a\x99\x99\x99\x99\x99\xb9\x3f\x9a\x99\x99\x99\x99\x99\xc9\x3f"
                    "\x9a\x99\x99\x99\x99\x99\xd9\xbf\xcd\xcc\x4c\x3f\xcd\xcc\xcc\x3d"
                    "\x00\x00\x00\xbf\x00\x00\x80\x3e\xcd\xcc\x4c\x3e\xcd\xcc\x4c\xbe"
                    "\x9a\x99\x99\xbe\xcd\xcc\xcc\x3d\x96\x00\x00\x00\xf4\xff\xff\xff";
                static_assert(sizeof(expected) - 1 == sizeof(packet));
                CHECK_EQ(std::memcmp(&packet, expected, sizeof(packet)), 0);
            }
        }
    }
}

TEST(gestures, binding_labels_and_capture) {
    using namespace ct;
    CHECK(binding_label(0).empty());
    CHECK_EQ(binding_label(0x20080), "L4 + R4");
    const std::string_view names[] = {
        "A",
        "B",
        "X",
        "Y",
        "Quick Access",
        "R3",
        "View",
        "R4",
        "R5",
        "R1",
        "D-pad down",
        "D-pad right",
        "D-pad left",
        "D-pad up",
        "Menu",
        "L3",
        "Steam",
        "L4",
        "L5",
        "L1",
        "Right pad press",
        "R2",
        "Left pad press",
        "L2",
    };
    std::string combined;
    unsigned index = 0;
    for (unsigned bit = 0; bit < 32; ++bit) {
        const auto mask = 1u << bit;
        if (!(mask & 0x0ccfffffu)) {
            CHECK(binding_label(mask).empty());
            continue;
        }
        CHECK_EQ(binding_label(mask), names[index]);
        if (index)
            combined += " + ";
        combined += names[index++];
    }
    CHECK_EQ(binding_label(UINT32_MAX), combined);
    BindingCapture capture(0);
    CHECK(!capture.update(0x80, 0));
    CHECK(!capture.update(0, .01));
    CHECK(!capture.update(0x80, .02));
    CHECK(!capture.update(0x20080, .04));
    CHECK_EQ(capture.update(0, .1), 0x20080u);
    CHECK_EQ(capture.update(std::nullopt, 10), 0u);
}

TEST(gestures, keyboard_contact_gaze_holds_and_release_grace) {
    using namespace ct;
    constexpr uint32_t left = 0x02000000, right = 0x00200000;
    for (const auto &observation :
         {KeyboardObservation{1, false, true, false}, KeyboardObservation{1, true, false, false},
          KeyboardObservation{1, true, true, false}, KeyboardObservation{.7, true, true, true}}) {
        KeyboardMode keyboard;
        keyboard.observe(observation, 1);
        ControllerInput input;
        input.received = 1;
        input.report.buttons = right;
        CHECK(!keyboard.update(input, true, 1, 1) && keyboard.contact);
        keyboard.observe({1.01, true, true, true}, 1.01);
        CHECK(!keyboard.update(input, true, 1.01, 1.01));
    }

    KeyboardMode keyboard;
    const auto update = [&](double now, uint32_t buttons, double trigger = 0, bool enabled = true,
                            double age = 0) {
        ControllerInput input;
        input.received = now - age;
        input.report.buttons = buttons;
        input.report.triggers[1] = trigger;
        return keyboard.update(input, enabled, now, now);
    };
    keyboard.observe({1, true, true, true}, 1);
    keyboard.observe({.99, true, true, false}, 1);
    CHECK(!update(1, right | 1) && keyboard.contact);
    CHECK(!update(1.01, right));
    CHECK(!update(1.02, 0));
    CHECK(!update(1.03, left, .8));
    CHECK(!update(1.04, 0));
    CHECK(!update(1.05, right, 0, false) && keyboard.contact);
    CHECK(!update(1.06, right));
    CHECK(!update(1.07, 0));
    CHECK(update(1.08, left | right));
    keyboard.observe({1.1, false, false, false}, 1.1);
    CHECK(update(1.1, 0, 0, true, 1) && keyboard.contact && !keyboard.released_at);
    CHECK(update(1.2, 0) && !keyboard.contact && keyboard.released_at == 1.2);
    CHECK(update(1.39, 0));
    CHECK(update(1.4, left) && !keyboard.released_at);
    CHECK(update(1.5, 0, .8) && !keyboard.released_at);
    CHECK(update(1.8, 1) && !keyboard.released_at);
    CHECK(update(1.9, 0) && keyboard.released_at == 1.9);
    CHECK(!update(2.11, 0) && !keyboard.released_at);
    keyboard.observe({2.12, true, true, true}, 2.12);
    CHECK(update(2.12, right));
    CHECK(!update(2.13, right, 0, false) && keyboard.contact);
}
