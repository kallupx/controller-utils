#include "test_harness.h"
#include "ui/presentation.h"
#include <atomic>
#include <cassert>
#include <thread>

namespace {
template <class Function> void rejects(Function function) {
    bool rejected = false;
    try {
        function();
    } catch (const std::exception &) {
        rejected = true;
    }
    assert(rejected);
}
} // namespace

TEST(ui_presentation, bounded_discrete_queues_and_latest_samples) {
    using namespace ct::ui;
    std::vector<Command> commands;
    std::vector<Event> events;
    for (bool event_queue : {false, true}) {
        Presentation channel;
        for (unsigned i = 0; i < 128; ++i) {
            if (event_queue)
                channel.emit(Action{std::to_string(i)});
            else
                channel.send(Feedback{true, "palm", std::to_string(i)});
        }
        rejects([&] {
            if (event_queue)
                channel.emit(Quit{});
            else
                channel.send(Operation::Quit);
        });
        assert(!channel.running());
        if (event_queue) {
            channel.events(events);
            assert(events.size() == 128);
            for (unsigned i = 0; i < events.size(); ++i)
                assert(std::get<Action>(events[i]).name == std::to_string(i));
        } else {
            channel.commands(commands);
            assert(commands.size() == 128);
            for (unsigned i = 0; i < commands.size(); ++i)
                assert(std::get<Feedback>(commands[i]).message == std::to_string(i));
        }
    }
    Presentation channel;
    channel.send(Operation::ShowSettings);
    for (unsigned i = 1; i <= 500; ++i) {
        channel.send(Controls{double(i), i, {}, {}, {}, {}, {}});
        BodyPose pose;
        pose.optical_time = pose.orientation_time = pose.position_time = i;
        channel.send(pose);
    }
    channel.send(Operation::Hide);
    channel.send(Controls{501, 501, {}, {}, {}, {}, {}});
    assert(channel.running());
    channel.commands(commands);
    assert(commands.size() == 4 && std::get<Operation>(commands[0]) == Operation::ShowSettings);
    assert(std::get<BodyPose>(commands[1]).optical_time == 500);
    assert(std::get<Operation>(commands[2]) == Operation::Hide);
    assert(std::get<Controls>(commands[3]).buttons == 501);
    channel.commands(commands);
    assert(commands.empty());
}

TEST(ui_presentation, exchanges_typed_events_across_threads) {
    using namespace ct::ui;
    Presentation channel;
    constexpr unsigned count = 500;
    std::atomic<unsigned> received{0};
    std::thread consumer([&] {
        std::vector<Command> commands;
        while (channel.running()) {
            channel.wait_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(50),
                               true);
            channel.commands(commands);
            for (const auto &message : commands) {
                const auto index = received++;
                assert(std::get<Feedback>(message).time == index + 1);
                channel.emit(KeyboardState{double(index + 1), true, true, false});
            }
        }
    });
    unsigned acknowledged = 0;
    std::vector<Event> events;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (unsigned i = 0; i < count; ++i) {
        channel.send(Feedback{true, "palm", "", double(i + 1)});
        if (i % 64 == 63 || i + 1 == count) {
            while (acknowledged <= i) {
                assert(std::chrono::steady_clock::now() < deadline);
                channel.events(events);
                for (const auto &event : events) {
                    const auto &state = std::get<KeyboardState>(event);
                    assert(state.time == ++acknowledged && state.visible && state.gaze_valid &&
                           !state.gaze_on_keyboard);
                }
                std::this_thread::yield();
            }
        }
    }
    channel.close();
    consumer.join();
    assert(received == count && acknowledged == count);
    channel.send(Operation::InputOff);
    std::vector<Command> commands;
    channel.commands(commands);
    assert(commands.empty());

    Presentation holds;
    Status baseline{}, updated{};
    updated.short_hold_ms = 500;
    updated.long_hold_ms = 1500;
    assert(baseline.short_hold_ms == 1000 && baseline.long_hold_ms == 5000);
    assert(!(baseline == updated));
    holds.send(std::make_unique<Status>(updated));
    holds.emit(HoldDurations{500, 1500});
    holds.commands(commands);
    holds.events(events);
    assert(commands.size() == 1 && *std::get<std::unique_ptr<Status>>(commands[0]) == updated);
    assert(events.size() == 1 && std::get<HoldDurations>(events[0]).short_hold_ms == 500 &&
           std::get<HoldDurations>(events[0]).long_hold_ms == 1500);
}
