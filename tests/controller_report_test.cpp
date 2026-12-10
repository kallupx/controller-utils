#include "test_harness.h"
#include "controller/report.h"
#include <algorithm>
#include <string_view>

TEST(controller_report, decodes_all_layouts_and_signed_limits) {
    for (const auto id : {0x42, 0x45, 0x47}) {
        for (const size_t size : {46, 54}) {
            if (id == 0x47 && size == 54)
                continue;
            std::vector<uint8_t> bytes(size);
            bytes[0] = id;
            bytes[1] = 0xfe;
            const auto word = [&](size_t offset, uint16_t value) {
                bytes[offset] = uint8_t(value);
                bytes[offset + 1] = uint8_t(value >> 8);
            };
            word(2, 0x3210);
            word(4, 0xabcd);
            word(6, 0x8000);
            word(8, 0x7fff);
            word(10, 0x8000);
            word(12, 0x7fff);
            word(14, 0xf000);
            word(16, 0x1000);
            const size_t pad = id == 0x47 ? 20 : 18;
            if (id == 0x47)
                word(18, 0x6789);
            word(pad, 0x8000);
            word(pad + 2, 0x7fff);
            word(pad + 4, 0xffff);
            word(pad + 6, 0x2000);
            word(pad + 8, 0xe000);
            word(pad + 10, 0x8000);
            if (id != 0x47)
                word(30, 0x1234);
            word(32, 0xfedc);
            word(34, 0x8000);
            word(36, 0x4000);
            word(38, 0x7fff);
            word(40, 0x8000);
            word(42, 0x4000);
            word(44, 0x7fff);
            std::fill(bytes.begin() + 46, bytes.end(), 0xaa);
            const auto report = ct::decode_report(bytes);
            CHECK_EQ(report.sequence, 0xfe);
            CHECK_EQ(report.buttons, 0xabcd3210u);
            const std::array<double, 2> triggers{0, 1}, left_stick{-1, 32767. / 32768},
                right_stick{-.125, .125};
            CHECK_EQ(report.triggers, triggers);
            CHECK_EQ(report.left_stick, left_stick);
            CHECK_EQ(report.right_stick, right_stick);
            const ct::Vector3 left_pad{-1, 32767. / 32768, 65535. / 32768}, right_pad{.25, -.25, 1};
            CHECK_EQ(report.left_pad, left_pad);
            CHECK_EQ(report.right_pad, right_pad);
            CHECK_EQ(report.sensor_tick, id == 0x47 ? 0xfedc * 32u : 0xfedc1234u);
            CHECK_EQ(report.clock_modulus, uint64_t(1) << (id == 0x47 ? 21 : 32));
            const double g = 9.80665, rad = std::acos(-1.) / 180;
            CHECK_NEAR(report.acceleration[0], -2 * g, 1e-10);
            CHECK_NEAR(report.acceleration[1], g, 1e-10);
            CHECK_NEAR(report.acceleration[2], 32767. / 16384 * g, 1e-10);
            CHECK_NEAR(report.angular_velocity[0], -2000 * rad, 1e-10);
            CHECK_NEAR(report.angular_velocity[1], 1000 * rad, 1e-10);
            CHECK_NEAR(report.angular_velocity[2], 32767. / 16.384 * rad, 1e-10);
        }
    }
    for (auto [id, length] : std::initializer_list<std::pair<int, int>>{
             {0x42, 0}, {0x42, 1}, {0x48, 46}, {0x47, 54}, {0x42, 45}, {0x45, 55}}) {
        std::vector<uint8_t> invalid(length, uint8_t(id));
        CHECK_THROWS(std::invalid_argument, ct::decode_report(invalid));
    }
}

TEST(controller_report, validates_serial_and_encodes_transient_settings) {
    for (std::string_view serial :
         {"TEST000000001", "ABCDEFGH", "ABC0123456789ABCDEF", "ABCDEFG", "abcdefgh", "ABC-1234"}) {
        std::array<uint8_t, 64> reply{1, 0xae, 0x14, 1};
        std::copy(serial.begin(), serial.end(), reply.begin() + 4);
        if (serial.size() >= 8 && serial.front() != 'a' && serial.find('-') == serial.npos)
            CHECK_EQ(ct::parse_serial(reply.data(), reply.size()), serial);
        else
            CHECK_THROWS(std::invalid_argument, ct::parse_serial(reply.data(), reply.size()));
        CHECK_THROWS(std::invalid_argument, ct::parse_serial(reply.data(), reply.size() - 1));
        reply[2] = 0x13;
        CHECK_THROWS(std::invalid_argument, ct::parse_serial(reply.data(), reply.size()));
    }
    for (auto [setting, value] : std::initializer_list<std::pair<int, int>>{
             {0x24, 0}, {0x24, 1}, {0x24, 50}, {0x24, 100}, {0x30, 0}, {0x30, 0x18}}) {
        const std::array<uint8_t, 64> expected{1, 0x87, 3, uint8_t(setting), uint8_t(value)};
        CHECK_EQ(ct::setting_report(setting, value), expected);
    }
    for (auto [setting, value] : std::initializer_list<std::pair<int, int>>{
             {0x24, 101}, {0x24, -1}, {0x24, 65536}, {0x30, 1}, {0x87, 0}, {0x124, 0}})
        CHECK_THROWS(std::invalid_argument, ct::setting_report(setting, value));
}
