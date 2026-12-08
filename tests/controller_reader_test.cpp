#include "test_harness.h"
#include "controller/reader.h"
#include "fake_controller.h"
#include <deque>

namespace {
std::vector<uint8_t> packet(uint32_t tick) {
    std::vector<uint8_t> bytes(46);
    bytes[0] = 0x45;
    for (unsigned i = 0; i < 4; ++i)
        bytes[30 + i] = uint8_t(tick >> (8 * i));
    return bytes;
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
} // namespace
TEST(controller_reader, behavior) {
    {
        double now = 0;
        unsigned opens = 0;
        auto state = std::make_shared<ct::test::FakeState>();
        state->feature_misses = 20;
        ct::ControllerReader reader(
            [&] {
                ++opens;
                return std::make_shared<ct::ControllerDevice>(
                    std::make_unique<ct::test::FakeTransport>(state));
            },
            [&] { return now; });
        assert(reader.poll(true).empty() && !reader.connected());
        assert(opens == 1 && state->feature_reads == 20);
        for (unsigned tick = 0; tick < 5; ++tick)
            assert(reader.poll(true).empty());
        assert(opens == 1 && state->feature_reads == 20);
        now = 1;
        assert(reader.poll(true).empty() && reader.connected());
        assert(opens == 2 && state->feature_reads == 21);
        assert(reader.device()->serial() == "TEST1234");
        assert(state->feature_reads == 21);
    }
    for (unsigned cycle = 0; cycle < 5; ++cycle) {
        double now = 100;
        unsigned opens = 0;
        auto state = std::make_shared<ct::test::FakeState>();
        state->time = now;
        ct::ControllerReader reader(
            [&] {
                ++opens;
                return std::make_shared<ct::ControllerDevice>(
                    std::make_unique<ct::test::FakeTransport>(state));
            },
            [&] { return now; });
        assert(reader.poll(false).empty() && !reader.connected() && opens == 0);
        for (uint32_t tick = 0; tick < 300; ++tick)
            state->pending.push_back(packet(tick));
        std::vector<ct::ControllerInput> reports;
        reports.reserve(128);
        const auto capacity = reports.capacity();
        double previous = 100;
        uint64_t tick = 0;
        for (auto size : {128u, 128u, 44u}) {
            reader.poll(true, reports);
            assert(reports.size() == size && reports.capacity() == capacity);
            for (const auto &input : reports) {
                assert(input.report.sensor_tick == tick++);
                assert(input.received > previous);
                previous = input.received;
            }
        }
        assert(reader.connected() && opens == 1 && !state->closed);
        auto session_device = reader.device();
        session_device->enable_ir(100);
        state->pending.push_back(packet(301));
        state->receive_error = ENODEV;
        state->reads_before_error = 1;
        assert(reader.poll(true).empty() && !reader.connected());
        assert(!state->closed && state->brightness == 100);
        session_device->restore();
        assert(state->brightness == 25);
        session_device.reset();
        assert(state->closed == 1);
        assert(reader.poll(true).empty() && opens == 1);
        now += 1;
        state->receive_error = 0;
        assert(reader.poll(true).empty() && opens == 2 && reader.connected());
        reader.close();
        reader.close();
        assert(state->closed == 2);
    }
    {
        unsigned attempts = 0;
        double now = 0;
        ct::ControllerReader reader(
            [&]() -> std::shared_ptr<ct::ControllerDevice> {
                ++attempts;
                throw std::runtime_error("controller absent");
            },
            [&] { return now; });
        assert(reader.poll(true).empty() && attempts == 1);
        now = .99;
        assert(reader.poll(true).empty() && attempts == 1);
        now = 1;
        assert(reader.poll(true).empty() && attempts == 2 && !reader.connected());
        assert(reader.poll(false).empty() && attempts == 2);
        ct::ControllerReader invalid([]() -> std::shared_ptr<ct::ControllerDevice> {
            throw std::invalid_argument("invalid identity");
        });
        rejects([&] { invalid.poll(true); });
        ct::ControllerReader missing([] { return std::shared_ptr<ct::ControllerDevice>(); });
        assert(missing.poll(true).empty() && !missing.connected());
    }
    {
        auto state = std::make_shared<ct::test::FakeState>();
        ct::ControllerReader reader([&] {
            return std::make_shared<ct::ControllerDevice>(
                std::make_unique<ct::test::FakeTransport>(state));
        });
        state->pending.push_back({0x45});
        rejects([&] { reader.poll(true); });
        reader.close();
        assert(state->closed == 1);
    }
}
