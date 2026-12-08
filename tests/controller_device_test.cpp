#include "test_harness.h"
#include "fake_controller.h"
#include "controller/device.h"
#include "platform/linux/error.h"
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <system_error>

namespace {
using ct::test::device;
using ct::test::FakeState;
} // namespace
TEST(controller_device, behavior) {
    {
        const auto state = std::make_shared<FakeState>();
        auto controller = device(state);
        for (unsigned cycle = 0; cycle < 5; ++cycle) {
            controller.enable_imu();
            controller.enable_ir(100);
            CHECK(state->raw && state->brightness == 100);
            controller.restore();
            CHECK(!state->closed && !state->raw && state->brightness == 25);
            CHECK(!controller.changed_imu && !controller.old_brightness);
            CHECK(controller.read(.01));
            const auto commands = state->commands.size();
            controller.restore();
            CHECK(state->commands.size() == commands);
        }
        controller.close();
        CHECK(state->closed == 1);
    }
    for (auto misses : {2u, 20u}) {
        const auto state = std::make_shared<FakeState>();
        state->feature_misses = misses;
        auto controller = device(state);
        if (misses == 20) {
            CHECK_THROWS(ct::TimeoutError, [&] {
                try {
                    controller.serial();
                } catch (const ct::TimeoutError &error) {
                    CHECK_EQ(std::string_view(error.what()), "feature query 0xae did not respond");
                    throw;
                }
            }());
            CHECK(state->feature_reads == 20 && std::abs(state->time - 1.4) < 1e-10);
            state->feature_misses = 0;
        }
        const unsigned expected_reads = misses + 1;
        CHECK(controller.serial() == "TEST1234" && state->feature_reads == expected_reads);
        const auto serial_commands = state->commands.size();
        for (unsigned tick = 0; tick < 5; ++tick)
            CHECK(controller.serial() == "TEST1234");
        CHECK(state->commands.size() == serial_commands && state->feature_reads == expected_reads);
        if (misses == 20)
            continue;
        controller.enable_imu();
        CHECK(controller.changed_imu && state->raw);
        controller.enable_ir(100);
        controller.enable_ir(60);
        CHECK(controller.old_brightness == 25 && state->brightness == 60);
        const auto count = state->commands.size();
        controller.close();
        CHECK(state->commands.size() == count + 2);
        CHECK(state->commands[count] == ct::setting_report(0x24, 25));
        CHECK(state->commands[count + 1] == ct::setting_report(0x30, 0));
        CHECK(controller.cleanup.imu_disabled_behavior_verified == true);
        CHECK(controller.cleanup.ir_returned_to_read_value == 25);
        controller.close();
        CHECK(state->closed == 1 && state->commands.size() == count + 2);
        CHECK_THROWS(std::exception, controller.read(0));
        CHECK_THROWS(std::exception, controller.serial());
    }
    {
        const auto state = std::make_shared<FakeState>();
        state->raw = true;
        state->brightness = 0;
        auto controller = device(state);
        controller.enable_imu();
        CHECK(!controller.changed_imu);
        controller.enable_ir(100);
        controller.close();
        CHECK(state->raw && state->brightness == 0 &&
              controller.cleanup.ir_returned_to_read_value == 0);
        CHECK(!controller.cleanup.imu_disabled_behavior_verified);
    }
    for (int code : {ENODEV, EIO, ENXIO, EPERM}) {
        const auto state = std::make_shared<FakeState>();
        auto controller = device(state);
        controller.enable_ir();
        state->restoration_error = code;
        if (code == EPERM)
            CHECK_THROWS(std::exception, controller.close());
        else
            controller.close();
        CHECK(state->closed == 1);
        CHECK(controller.cleanup.device_disconnected == (code != EPERM));
        controller.close();
        CHECK(state->closed == 1);
    }
    {
        const auto state = std::make_shared<FakeState>();
        auto controller = device(state);
        controller.enable_imu();
        state->ignore_disable = true;
        CHECK_THROWS(std::exception, controller.close());
        CHECK(controller.cleanup.imu_disabled_behavior_verified == false && state->closed == 1);
    }
    for (const auto &[menu, stuck] : {std::pair{false, false}, {true, true}, {true, false}}) {
        const auto state = std::make_shared<FakeState>();
        state->reports = false;
        state->bluetooth_menu_available = menu;
        state->bluetooth_menu_stuck = stuck;
        auto controller = device(state);
        if (stuck) {
            controller.enable_imu();
            CHECK(controller.changed_imu && state->raw);
            controller.close();
        } else {
            CHECK_THROWS(std::runtime_error, controller.enable_imu());
            CHECK(!controller.changed_imu);
        }
        CHECK_EQ(state->menu_resets, unsigned(menu));
    }
    {
        const ct::test::TempDir directory("hid");
        const auto &root = directory.path;
        auto write = [&](const char *node, const char *text) {
            const auto path = root / node / "device";
            std::filesystem::create_directories(path);
            std::ofstream(path / "uevent") << text;
        };
        CHECK(!ct::LinuxHidTransport::discover(ct::ControllerConnection::Bluetooth, root,
                                               "/test-dev"));
        write("hidraw0", "HID_ID=0003:000028DE:00001304\nHID_PHYS=usb/input1\n");
        write("hidraw1", "HID_ID=0003:000028DE:00001304\nHID_PHYS=usb/input2\n");
        write("hidraw2", "HID_ID=0005:000028DE:00001303\n");
        write("hidraw3", "HID_ID\n");
        CHECK(ct::LinuxHidTransport::discover(ct::ControllerConnection::Puck, root, "/test-dev") ==
              "/test-dev/hidraw1");
        CHECK(ct::LinuxHidTransport::discover(ct::ControllerConnection::Bluetooth, root,
                                              "/test-dev") == "/test-dev/hidraw2");
        write("hidraw4", "HID_ID=0005:000028DE:00001303\n");
        CHECK(!ct::LinuxHidTransport::discover(ct::ControllerConnection::Bluetooth, root,
                                               "/test-dev"));
    }
}
