#include "test_harness.h"
#include "fake_controller.h"
#include "platform/linux/child.h"
#include "tracking/optical_session.h"
#include <cassert>
#include <fcntl.h>
#include <netinet/in.h>
#include <tuple>

namespace {
using namespace ct;

class TestRuntime final : public RuntimeView {
  public:
    RigidPose head{1, 0, 0, 0, 0, 1, 0, 1.6, 0, 0, 1, 0};
    std::optional<unsigned> dashboard_pointer;
    bool cursor_available = false, cursor_active = false;
    unsigned touchpad_updates = 0;
    std::string serial(uint32_t index) override {
        return index == 0 ? "HEADSET" : "controllerutils-sc26-input-TEST1234";
    }
    std::optional<RigidPose> head_pose(int = 1) override {
        return head;
    }
    std::optional<unsigned> primary_dashboard_device() override {
        return dashboard_pointer;
    }
    bool set_menu_cursor(MenuCursor mode) override {
        touchpad_updates += mode == MenuCursor::Touchpad;
        cursor_active = mode == MenuCursor::Touchpad && cursor_available;
        return cursor_active;
    }
};

struct SteamUiFakeState {
    std::vector<FilterEvent> pending;
    bool stopped = false, confirm = true, enabled = false;
};
class FakeSteamUi final : public SteamUiSession {
    SteamUiFakeState &state;

  public:
    explicit FakeSteamUi(SteamUiFakeState &state) : state(state) {}
    bool running() const override {
        return !state.stopped;
    }
    void send(const FilterRequest &request) override {
        state.enabled = request.enabled;
        if (state.confirm)
            state.pending.emplace_back(ct::FilterState{request.enabled, request.enabled ? 0 : -1,
                                                       "TEST1234", monotonic_time(), "off"});
    }
    std::vector<FilterEvent> poll() override {
        return std::exchange(state.pending, {});
    }
    void close() override {
        state.stopped = true;
    }
};

int64_t micros = 100000000;
int pair_fd[2]{}, gate_fd[2]{}, beam_fd[2]{};
int input_connect_error = 0;
class Camera final : public ChildChannel {
  public:
    std::vector<json::Value> events;
    bool lit = false, stopped = false, guided = false, checking_resume = false, resumed = false;
    unsigned restarts = 0;
    unsigned ready_requests = 0, gravity_samples = 0;
    std::optional<int> exit_status() override {
        return {};
    }
    void send(const std::string &bytes) override {
        auto msg = json::parse(bytes);
        const auto op = json::string(json::field(msg.get(), "op"));
        if (op == "lit")
            lit = true;
        if (op == "request_ready")
            ++ready_requests;
        if (op == "reacquire")
            ++restarts;
        if (op == "check_resume")
            checking_resume = true;
        if (op == "resume")
            resumed = true;
        guided |= json_object_object_get_ex(msg.get(), "prior", nullptr);
        gravity_samples += json_object_object_get_ex(msg.get(), "up", nullptr);
    }
    std::vector<json::Value> poll() override {
        return std::exchange(events, {});
    }
    std::vector<json::Value> close(const std::string &msg, double) override {
        stopped = msg.find("stop") != std::string::npos;
        return {};
    }
    void emit(const char *op, double time, const Vector3 &point = {.1, -.2, -.5}) {
        auto msg = json::parse(
            R"({"transform":[1,0,0,0.1,0,1,0,-0.2,0,0,1,-0.5],"point":[0.1,-0.2,-0.5],"origin":[0,0,0],"direction":[0.236962,-0.360397,-0.902188]})");
        json_object_object_add(msg.get(), "op", json_object_new_string(op));
        json_object_object_add(msg.get(), "time", json_object_new_double(time));
        json_object_object_add(msg.get(), "point", json::value(point));
        events.push_back(std::move(msg));
    }
};
} // namespace
extern "C" int __real_clock_gettime(clockid_t, timespec *);
extern "C" int __wrap_clock_gettime(clockid_t id, timespec *out) {
    if (!ct::test::wrap_optical || (id != CLOCK_MONOTONIC && id != CLOCK_MONOTONIC_RAW))
        return __real_clock_gettime(id, out);
    *out = {micros / 1000000, (micros % 1000000) * 1000};
    return 0;
}
extern "C" int __real_connect(int, const sockaddr *, socklen_t);
extern "C" int __wrap_connect(int fd, const sockaddr *addr, socklen_t size) {
    if (ct::test::debugger_port && addr->sa_family == AF_INET && size == sizeof(sockaddr_in)) {
        auto endpoint = *reinterpret_cast<const sockaddr_in *>(addr);
        if (endpoint.sin_port == htons(8080) &&
            endpoint.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            endpoint.sin_port = htons(ct::test::debugger_port);
            return __real_connect(fd, reinterpret_cast<const sockaddr *>(&endpoint), size);
        }
    }
    if (!ct::test::wrap_optical)
        return __real_connect(fd, addr, size);

    assert(addr->sa_family == AF_UNIX);
    const auto &socket = *reinterpret_cast<const sockaddr_un *>(addr);
    if (std::strstr(socket.sun_path + 1, ".beam.")) {
        if (dup3(beam_fd[0], fd, O_CLOEXEC) < 0)
            return -1;
        close(std::exchange(beam_fd[0], -1));
        return 0;
    }
    const bool gate = std::strstr(socket.sun_path + 1, ".input.");
    if (gate && input_connect_error) {
        errno = input_connect_error;
        return -1;
    }
    return dup3(gate ? gate_fd[0] : pair_fd[0], fd, O_CLOEXEC) < 0 ? -1 : 0;
}
TEST(optical_session, acquisition_input_and_resume) {
    using namespace ct;
    const ct::test::ScopedWrapOptical wrap;
    for (auto *fd : {pair_fd, gate_fd, beam_fd})
        assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fd) == 0);
    TestRuntime runtime;
    runtime.dashboard_pointer = 3;
    auto hid = std::make_shared<ct::test::FakeState>();
    auto device =
        std::make_shared<ControllerDevice>(std::make_unique<ct::test::FakeTransport>(hid));
    TrackingCalibration cal{
        "HEADSET", {1, "TEST1234", {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, {}}, {0, .01, -.02}, false};
    Camera *camera{};
    std::optional<TrackingCalibration> saved;
    SteamUiFakeState filter;
    const auto make_camera =
        [&](const std::vector<std::string> &args) -> std::unique_ptr<ChildChannel> {
        assert((args == std::vector<std::string>{"/test/optical/frame_optical_worker", "HEADSET"}));
        auto child = std::make_unique<Camera>();
        camera = child.get();
        return child;
    };
    const auto make_filter = [&](const std::string &, bool) {
        return std::make_unique<FakeSteamUi>(filter);
    };
    OpticalSession session(runtime, device, cal, {}, "/test", make_camera, make_filter,
                           [&](const auto &value) { saved = value; });
    optical::Packet packet{};
    const auto receive = [&] {
        optical::Packet next{};
        while (const auto size = recv(pair_fd[1], &next, sizeof(next), MSG_TRUNC)) {
            if (size < 0) {
                assert(errno == EAGAIN || errno == EWOULDBLOCK);
                break;
            }
            assert(next.read_header(size));
            packet = next;
        }
    };
    ControllerInput report{};
    report.report.acceleration = {0, 9.80665, 0};
    report.report.angular_velocity[1] = .004;
    bool ui = false, gate_ready = false, stalled = false;
    auto step = [&] {
        micros += 5000;
        if (!stalled)
            report.report.sensor_tick += 5000;
        report.received = monotonic_time();
        session.controls(report, ui, false);
        auto pose = session.step({report});
        receive();
        int32_t index;
        if (gate_ready)
            while (recv(gate_fd[1], &index, sizeof(index), 0) == sizeof(index)) {
                assert(index == 0);
                assert(send(gate_fd[1], &index, sizeof(index), 0) == sizeof(index));
            }
        return pose;
    };
    const auto advance = [&](int frames, std::optional<bool> tracked = true) {
        std::optional<BodyPoseMessage> pose;
        while (frames--) {
            pose = step();
            assert(!tracked || pose.has_value() == *tracked);
        }
        return pose;
    };
    micros += 6000000;
    assert(!step() && !hid->raw && hid->brightness == 25);
    camera->events.push_back(
        json::parse(R"({"op":"waiting","message":"Waiting for Frame to wake."})"));
    camera->emit("light", raw_time());
    assert(!step() && !hid->raw && hid->brightness == 25 && camera->ready_requests == 1);
    assert(!step() && session.status == "Waiting for Frame to wake.");
    camera->emit("ready", raw_time());
    camera->emit("ready", raw_time());
    assert(!step() && hid->raw && hid->brightness == 0);
    camera->emit("light", raw_time());
    advance(220, false);
    assert(camera->lit && hid->raw && camera->gravity_samples > 0);
    assert(saved && saved->gyro_calibrated &&
           std::abs(saved->body.gyro_bias_report_rad_s[1] - .004) < 1e-9);
    camera->emit("seed", raw_time() - .25);
    assert(!step() && !session.acquired());
    camera->emit("led", raw_time() - .075);
    auto pose = step();
    assert(session.acquired());
    const auto acquisition_samples = camera->gravity_samples;
    assert(pose && distance(pose->position, {.1, 1.39, -.48}) < .0001);
    assert(pose->position_time == raw_time() && pose->time < pose->position_time - .07);
    micros += 1000;
    assert(!session.step({}));
    advance(10);
    assert((packet.input.flags & 2) && !(packet.input.flags & 1));
    assert(camera->gravity_samples == acquisition_samples);
    ui = true;
    for (const auto &[error, confirm, frames] :
         {std::tuple{EACCES, true, 8}, {ECONNREFUSED, false, 160}, {ECONNREFUSED, true, 40}}) {
        input_connect_error = error;
        filter.confirm = confirm;
        advance(frames);
        assert(!(packet.input.flags & 1));
    }
    hid->bluetooth_menu_available = true;
    report.report.triggers[1] = .8;
    advance(100);
    assert(!hid->bluetooth_menu_active && !(packet.input.flags & 1));
    report.report.triggers[1] = 0;
    advance(130);
    assert(hid->bluetooth_menu_active && (packet.input.flags & 7) == 7);
    for (const auto pull : {.8, 0.}) {
        report.report.triggers[1] = pull;
        advance(2);
        assert(pull ? packet.input.trigger > .5 : packet.input.trigger == 0);
    }
    const auto pressure = [&](double force) {
        report.report.buttons = 0x02200000;
        report.report.left_pad[2] = report.report.right_pad[2] = force;
        advance(2);
        assert((packet.input.buttons & 80u) == 80u);
        assert(bool(packet.input.buttons & 32u) == bool(packet.input.buttons & 128u));
        return bool(packet.input.buttons & 32u);
    };
    for (const auto &[force, clicked] :
         {std::pair{.09, false}, {.14, true}, {.09, true}, {.06, false}})
        assert(pressure(force) == clicked);
    report.report.left_pad[2] = report.report.right_pad[2] = 0;
    BindingResult remapped;
    remapped.held.set(binding_index(BindingAction::Select));
    remapped.click = 0x80 | 0x100;
    session.binding_input(remapped);
    report.report.buttons = remapped.click;
    report.report.right_stick[0] = .4;
    assert(advance(2) && packet.input.trigger == 1 && packet.input.stick_x > .39 &&
           hid->bluetooth_menu_active);
    session.binding_input({});
    report.report.buttons = 0;
    report.report.right_stick[0] = 0;
    assert(advance(2) && packet.input.trigger == 0);
    report.report.buttons = 0x10;
    assert(advance(2) && !hid->bluetooth_menu_active && !(packet.input.flags & 1));
    report.report.buttons = 0;
    advance(120);
    assert(hid->bluetooth_menu_active);
    filter.confirm = false;
    advance(160);
    assert(!hid->bluetooth_menu_active && !(packet.input.flags & 1));
    filter.confirm = true;
    ui = false;
    assert(advance(2) && !(packet.input.flags & 1));
    input_connect_error = 0;
    advance(160);
    camera->emit("led", raw_time() - .075);
    pose = step();
    assert(pose);
    ui = true;
    advance(4);
    assert((packet.input.flags & 2) && !(packet.input.flags & 1));
    gate_ready = true;
    advance(4);
    assert((packet.input.flags & 3) == 3);
    assert(packet.version == optical::Packet::PointerAngleVersion &&
           packet.input.pointer_angle_deg == DefaultPointerAngle &&
           packet.trackpad_sensitivity_percent == 100);
    Settings options;
    options.pointer_angle_deg = 0;
    session.update_options(options);
    assert(advance(2) && packet.input.pointer_angle_deg == 0 && (packet.input.flags & 3) == 3);
    report.report.buttons = 0x00200000;
    advance(4);
    int32_t target;
    assert(recv(beam_fd[1], &target, sizeof(target), 0) == sizeof(target) && target == 3);
    assert((packet.input.flags & 3) == 3 && (packet.input.buttons & 16u));
    remapped = {};
    remapped.held.set(binding_index(BindingAction::Secondary));
    remapped.held.set(binding_index(BindingAction::Back));
    remapped.secondary = 0x20;
    session.binding_input(remapped);
    report.report.buttons = 0x20 | 2;
    assert(advance(2) && packet.input.grip == 1 && (packet.input.buttons & 1) &&
           (packet.input.flags & 1));
    session.binding_input({});
    report.report.buttons = 0;
    assert(step());
    assert(recv(beam_fd[1], &target, sizeof(target), 0) == 0);
    assert((packet.input.flags & 3) == 3);
    runtime.cursor_available = true;
    report.report.buttons = 0x00200000;
    advance(3);
    assert(runtime.cursor_active && (packet.input.flags & wire::TouchpadCursor));
    options.pointer_angle_deg = -24;
    options.trackpad_sensitivity_percent = 150;
    report.report.right_pad[0] = .25;
    session.update_options(options);
    assert(advance(2) && packet.input.pointer_angle_deg == -24 &&
           (packet.input.flags & wire::TouchpadCursor));
    assert(packet.version == optical::Packet::Version &&
           packet.trackpad_sensitivity_percent == 150 && packet.input.pad_x == .25f);
    options.trackpad_sensitivity_percent = 100;
    session.update_options(options);
    assert(advance(2) && packet.version == optical::Packet::PointerAngleVersion &&
           packet.trackpad_sensitivity_percent == 100 && packet.input.pad_x == .25f);
    report.report.right_pad[0] = 0;
    const auto cursor_updates = runtime.touchpad_updates;
    advance(12);
    assert(runtime.touchpad_updates > cursor_updates &&
           runtime.touchpad_updates - cursor_updates <= 3);
    runtime.dashboard_pointer.reset();
    advance(6);
    assert(!runtime.cursor_active && !(packet.input.flags & wire::TouchpadCursor));
    runtime.dashboard_pointer = 3;
    report.report.buttons = 0;
    assert(camera->guided);
    const auto before_bearing = step();
    assert(before_bearing);
    for (int i = 0; i < 24; ++i) {
        if (i % 6 == 0)
            camera->emit("bearing", raw_time() - .01);
        const auto next = step();
        assert(next && next->time == pose->time);
    }
    const auto after_bearing = step();
    assert(after_bearing && after_bearing->position[0] > before_bearing->position[0] + .003);
    camera->emit("led", raw_time() - .01);
    const auto before_loss = step();
    assert(before_loss && before_loss->time > pose->time);
    advance(40);
    report.report.acceleration[0] = 2.8;
    report.report.angular_velocity[1] = .25;
    advance(56);
    const auto moving = step();
    assert(moving && moving->position[0] > before_loss->position[0] + .045);
    assert(std::abs(dot(moving->orientation, pose->orientation)) < .9999);
    report.report.acceleration[0] = -3.8;
    advance(96);
    const auto reversed = step();
    assert(reversed && reversed->position[0] < moving->position[0] - .04);
    report.report.acceleration[0] = -6;
    advance(180);
    const auto still = step();
    assert(still && distance(still->position, pose->position) <= .350001);
    assert((packet.input.flags & 3) == 3);
    assert(packet.input.pose_time - moving->time > 1.);
    report.report.acceleration[0] = 0;
    micros += 80000;
    report.report.sensor_tick += 80000;
    assert(step());
    advance(6);
    const double returned = raw_time() - .01;
    camera->emit("led", returned);
    auto recovered = step();
    assert(recovered && recovered->time == returned);
    assert(distance(recovered->position, still->position) < .02);
    recovered = advance(31, std::nullopt);
    assert(recovered && distance(recovered->position, pose->position) < .03);
    const auto command_count = hid->commands.size();
    stalled = true;
    advance(25, std::nullopt);
    assert(hid->commands.size() == command_count + 1 && session.acquired());
    stalled = false;
    advance(10, std::nullopt);

    gate_ready = false;
    advance(110, std::nullopt);
    assert(!(packet.input.flags & 1) && !filter.enabled);
    gate_ready = true;
    advance(175, std::nullopt);
    assert((packet.input.flags & 1) && filter.enabled);
    filter.pending.emplace_back(FilterError{"Steam UI restarted"});
    assert(step() && session.input_state().error == "Steam UI restarted");
    advance(4, std::nullopt);
    assert(!(packet.input.flags & 1) && !filter.enabled && !filter.stopped);
    advance(175, std::nullopt);
    assert(packet.input.flags & 1);
    ui = false;
    advance(2);
    assert(!(packet.input.flags & 1));

    Bindings recovery_bindings;
    BindingActions recovery_actions;
    recovery_actions.set(binding_index(BindingAction::Realign));
    recovery_actions.set(binding_index(BindingAction::Restart));
    BindingRouter recovery_router;
    const auto recovery_step = [&] {
        const auto actions = recovery_router.update(recovery_bindings, recovery_actions,
                                                    report.report.buttons, raw_time(), true);
        session.binding_input(actions);
        return step();
    };
    runtime.head = rigid_pose({std::cos(.27), 0, std::sin(.27), 0}, {0, 1.6, 0});
    report.report.angular_velocity = {};
    const auto before_heading = recovery_step();
    report.report.buttons = 0x4040;
    for (int i = 0; i < 240; ++i)
        assert(recovery_step());
    const auto ready = session.presentation();
    assert(ready && ready->state == "restart");
    assert(before_heading && camera->restarts == 0);
    report.report.buttons = 0;
    const auto aligned = recovery_step();
    assert(aligned && aligned->time == before_heading->time && camera->restarts == 0);
    const auto back = rotate(aligned->orientation, {0, 0, 1});
    assert(std::abs(std::atan2(back[0], back[2]) - .54) < 1e-6);

    report.report.buttons = 0x4040;
    for (int i = 0; i < 1000; ++i)
        assert(recovery_step());
    const auto old_seed = raw_time() - .02;
    assert(recovery_step() && camera->restarts == 1 && session.guide.started &&
           !session.acquired());
    camera->emit("seed", old_seed);
    for (int i = 0; i < 40; ++i)
        assert(recovery_step());
    assert(camera->restarts == 1 && session.guide.started);
    report.report.buttons = 0;
    const double fresh_led = raw_time() - .03;
    camera->emit("led", fresh_led);
    const auto during_restart = recovery_step();
    assert(during_restart && during_restart->time == fresh_led && session.guide.started);
    camera->emit("seed", raw_time() - .12);
    assert(recovery_step() && !session.acquired());
    camera->emit("led", raw_time() - .01);
    assert(recovery_step() && session.acquired() && camera->restarts == 1);

    const auto previous = step();
    runtime.head[3] += 2.5;
    session.acquire();
    advance(50);
    assert(previous && !session.acquired());
    camera->emit("seed", raw_time() - .2);
    assert(step() && !session.acquired());
    camera->emit("led", raw_time() - .01);
    const auto reanchored = step();
    assert(reanchored && session.acquired() &&
           reanchored->position[0] - previous->position[0] > 2.2);
    const auto checkpoint = session.checkpoint();
    assert(checkpoint);

    const auto before_burst = step();
    assert(before_burst);
    report.report.sensor_tick += 42000;
    micros += 5000;
    assert(!step() && session.acquired() && (packet.input.flags & 2));
    assert(packet.input.pose_time == before_burst->orientation_time);
    micros += 50000;
    const auto clock_recovered = step();
    assert(clock_recovered && session.acquired() && camera->restarts == 2);

    camera->emit("disconnected", raw_time());
    try {
        step();
        assert(false);
    } catch (const CameraDisconnected &) {
    }
    session.close();
    assert(camera->stopped && !hid->raw && hid->brightness == 25);

    runtime.head = rigid_pose({std::cos(.35), 0, -std::sin(.35), 0}, {2.5, 1.6, 0});
    const auto wake = [&](const Vector3 &movement, const Vector3 &gravity, bool same_device,
                          bool picked_up = false, bool timeout = false) {
        auto anchor = *checkpoint;
        if (!same_device)
            anchor.controller_serial = "ANOTHER";
        micros += 60000000;
        OpticalSession waking(runtime, device, *saved, {}, "/test", make_camera, make_filter, {},
                              anchor);
        report.report.acceleration = gravity;
        const auto tick = [&] {
            micros += 5000;
            report.report.sensor_tick += 5000;
            report.received = monotonic_time();
            const auto result = waking.step({report});
            receive();
            return result;
        };
        camera->emit("ready", raw_time());
        assert(!tick() && camera->checking_resume == same_device);
        camera->emit("light", raw_time());
        std::optional<BodyPoseMessage> preview;
        for (int i = 0; i < 220; ++i)
            preview = tick();
        const bool expect_preview = same_device && gravity[0] == 0;
        assert(bool(preview) == expect_preview && !waking.acquired() && !(packet.input.flags & 2));
        assert(camera->guided == expect_preview);
        if (preview) {
            assert(preview->time == anchor.pose.time && preview->position == anchor.pose.position);
            const auto feedback = waking.presentation();
            assert(feedback && !feedback->active);
        }
        if (picked_up) {
            report.report.angular_velocity[1] = 1;
            report.report.acceleration[1] += 2.6;
            for (int i = 0; i < 24; ++i) {
                preview = tick();
                assert(preview && !waking.acquired() && !(packet.input.flags & 2));
            }
            assert(!waking.checkpoint());
            assert(std::abs(dot(preview->orientation, anchor.pose.orientation)) < .999);
            assert(distance(preview->position, anchor.pose.position) > .006);
            report.report.angular_velocity = {};
            report.report.acceleration = gravity;
            if (timeout) {
                for (int i = 0; i < 180; ++i)
                    preview = tick();
                assert(!preview && !waking.checkpoint());
            }
        }
        const auto point = transform_point(inverse_pose(runtime.head), add(anchor.led, movement));
        camera->emit("led", raw_time() - .01, point);
        const bool expect_resume = expect_preview && !timeout && norm(movement) < .15;
        assert(bool(tick()) == expect_resume && !camera->resumed && !waking.acquired());
        camera->emit("led", raw_time() - .01, point);
        const auto restored = tick();
        assert(camera->resumed == expect_resume && bool(restored) == expect_resume);
        if (restored) {
            assert(distance(restored->position, reanchored->position) < .03);
            assert(std::abs(dot(restored->orientation, preview->orientation)) > .9999);
        } else {
            assert(!waking.checkpoint());
            camera->emit("seed", raw_time() - .01);
            assert(tick() && waking.acquired());
        }
    };
    wake({}, {0, 9.80665, 0}, true);
    wake({.4, 0, 0}, {0, 9.80665, 0}, true);
    wake({}, {9.80665, 0, 0}, true);
    wake({}, {0, 9.80665, 0}, false);
    wake({}, {0, 9.80665, 0}, true, true);
    wake({.4, 0, 0}, {0, 9.80665, 0}, true, true);
    wake({}, {0, 9.80665, 0}, true, true, true);
    for (const int fd : {pair_fd[0], pair_fd[1], gate_fd[0], gate_fd[1], beam_fd[1]})
        close(fd);

    InertialPosition drift;
    drift.sample(1, {}, 0);
    assert(drift.observe(1, {}, 1));
    for (int i = 1; i <= 400; ++i)
        drift.sample(1 + i * .01, {.22, 0, 0}, 0);
    assert(norm(*drift.value(5)) < .05);
}
