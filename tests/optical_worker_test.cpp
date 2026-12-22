#include "test_harness.h"
#include "../tools/frame_optical_core.h"
#include "platform/linux/child.h"
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace {
using namespace ct;
using namespace ct::frame;
constexpr Vector3 Led{.025, .033, .48};

Cameras cameras(int width = 240, int height = 200, double focal = 190) {
    Cameras result;
    for (size_t i = 0; i < result.size(); ++i) {
        result[i].serial = std::to_string(i);
        result[i].width = width;
        result[i].height = height;
        result[i].focal = {focal, focal};
        result[i].center = {width / 2., height / 2.};
        result[i].distortion = {.05, -.004, 0, 0};
        result[i].origin = {(i % 2 ? 1 : -1) * (i < 2 ? .04 : .065), i < 2 ? 0 : .035, 0};
    }
    return result;
}

struct Exposure {
    std::array<std::vector<uint8_t>, 4> bytes;
    Images views{};
    const Cameras &cams;
    unsigned mask;
    explicit Exposure(const Cameras &cams, unsigned mask = 15) : cams(cams), mask(mask) {
        for (size_t i = 0; i < views.size(); ++i)
            if (mask & (1U << i)) {
                const auto &c = cams[i];
                bytes[i].assign((c.width + 3) * c.height, 25);
                views[i] = {bytes[i].data(), c.width, c.height, c.width + 3};
            }
    }
    void point(Vector3 led, uint8_t level = 220) {
        for (size_t i = 0; i < views.size(); ++i)
            if (views[i]) {
                const auto p = cams[i].project(led);
                pixel(i, std::nearbyint(p[0]), std::nearbyint(p[1]), level);
            }
    }
    void pixel(size_t i, int x, int y, uint8_t value) {
        bytes[i].at(y * views[i].stride + x) = value;
    }
};

void baseline(LedTracker &tracker, const Images &images, std::optional<Vector3> prior = {},
              bool resume = false) {
    for (int i = 0; i < 5; ++i)
        CHECK(!tracker.update(1 + i * .03, images, false, prior, resume));
}
std::optional<Fix> track(LedTracker &tracker, const Images &images,
                         std::optional<Vector3> prior = {}, bool resume = false) {
    CHECK(!tracker.update(2, images, true, prior, resume));
    CHECK(!tracker.update(2.03, images, true, prior, resume));
    return tracker.update(2.06, images, true, prior, resume);
}

std::string profile() {
    const std::string coords = R"("position":[0,0,0],"plus_x":[1,0,0],"plus_z":[0,0,1])";
    std::string rig, metadata;
    constexpr std::array names{"slam_left", "slam_right", "upper_left", "upper_right"};
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string name = names[i];
        if (i) {
            rig += ',';
            metadata += ',';
        }
        rig +=
            "{\"sourceCamera\":\"" + name + "\",\"cameraModel\":\"kb\",\"width\":" +
            (i < 2 ? "1056,\"height\":1024," : "640,\"height\":480,") +
            (i < 2    ? ""
             : i == 2 ? "\"parent\":\"Cam1\","
                      : "\"parent\":\"Cam0\",") +
            "\"extrinsics\":{\"__units\":\"mm\"," + coords +
            R"(},"intrinsics":{"fx":400,"fy":400,"cx":320,"cy":240,"k1":0,"k2":0,"k3":0,"k4":0}})";
        metadata += "\"" + name + "\":{\"serialNumber\":\"" + std::to_string(i) + "\"}";
    }
    return R"({"version":1,"device":{"device_serial_number":"HEADSET","cv":{"cad_from_cal":{)" +
           coords + "}},\"head\":{" + coords + "}},\"rig\":{\"cameras\":[" + rig +
           "]},\"metadata\":{\"cameras\":{" + metadata + "}}}";
}
void packet(int socket, const std::string &text, int fd = -1, int second = -1) {
    alignas(cmsghdr) char control[CMSG_SPACE(2 * sizeof(int))]{};
    iovec body{const_cast<char *>(text.data()), text.size()};
    msghdr message{};
    message.msg_iov = &body;
    message.msg_iovlen = 1;
    if (fd >= 0) {
        message.msg_control = control;
        const std::array descriptors{fd, second};
        const size_t bytes = (second >= 0 ? 2 : 1) * sizeof(int);
        message.msg_controllen = CMSG_SPACE(bytes);
        auto *rights = CMSG_FIRSTHDR(&message);
        rights->cmsg_level = SOL_SOCKET;
        rights->cmsg_type = SCM_RIGHTS;
        rights->cmsg_len = CMSG_LEN(bytes);
        std::memcpy(CMSG_DATA(rights), descriptors.data(), bytes);
    }
    CHECK(sendmsg(socket, &message, MSG_NOSIGNAL) == ssize_t(text.size()));
}
json::Value reply(int socket) {
    char body[96];
    const auto n = recv(socket, body, sizeof(body), MSG_DONTWAIT);
    CHECK(n > 0);
    return json::parse({body, size_t(n)});
}
} // namespace

TEST(optical_worker, camera_calibration_and_lease_protocol) {
    auto config = profile();
    const auto cal = json::parse(config);
    CHECK_EQ(calibration(cal.get(), "HEADSET").cameras[3].height, 480);
    CHECK_THROWS(std::invalid_argument, calibration(cal.get(), "OTHER"));
    config.replace(config.find("1056"), 4, "1055");
    CHECK_THROWS(std::invalid_argument, calibration(json::parse(config).get()));
    auto missing = json::field(json::field(cal.get(), "rig"), "cameras");
    json_object_array_del_idx(missing, 3, 1);
    CHECK_THROWS(std::invalid_argument, calibration(cal.get()));

    const auto open_before = ct::test::fd_count();
    const uint8_t *retained = nullptr, *evicted = nullptr;
    {
        int fds[2];
        CHECK_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds), 0);
        const FileDescriptor peer(fds[0]);
        CameraFeed feed{FileDescriptor(fds[1])};
        packet(peer.get(), profile());
        CHECK(feed.handshake("HEADSET"));
        const FileDescriptor memory(
            memfd_create("synthetic-camera", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        CHECK(memory);
        const auto page = sysconf(_SC_PAGESIZE);
        const uint8_t bytes[]{1, 2, 3, 0, 4, 5, 6, 0};
        CHECK_EQ(write(memory.get(), bytes, sizeof(bytes)), ssize_t(sizeof(bytes)));
        CHECK_EQ(pwrite(memory.get(), bytes, sizeof(bytes), page), ssize_t(sizeof(bytes)));
        const FileDescriptor ro(
            open(("/proc/self/fd/" + std::to_string(memory.get())).c_str(), O_RDONLY | O_CLOEXEC));
        const auto c = cameras(3, 2);
        const uint8_t *seen = nullptr;
        const auto use = [&](bool ir, double time, const Images &images) {
            CHECK(ir && time == 1 && images[0].stride == 4 && !images[1]);
            CHECK_EQ(images[0].row(1)[2], 6);
            char unacknowledged;
            CHECK(recv(peer.get(), &unacknowledged, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN);
            seen = images[0].data;
        };
        int64_t seq = 0;
        const auto send_frame = [&](std::string layout, int fd, bool shared = true) {
            const auto body = "{\"seq\":" + std::to_string(++seq) +
                              ",\"time\":1,\"exposure\":\"ir\"," +
                              (shared ? "\"storage\":\"udmabuf\",\"scene_control\":1," : "") +
                              "\"views\":[[\"0\"," + layout + "]]}";
            packet(peer.get(), body, fd);
        };
        send_frame("4", memory.get(), false);
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, false));
        CHECK_EQ(fcntl(memory.get(), F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE), 0);
        send_frame("8192", memory.get(), false);
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, false));
        send_frame("4", memory.get(), false);
        CHECK(feed.frame(c, use, false));
        CHECK_EQ(json::encode(reply(peer.get()).get()), "{\"release\":3}");
        packet(peer.get(), R"({"seq":3,"time":1,"exposure":"ir","views":[["0",4]]})", memory.get());
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, false));

        const auto offset = std::to_string(page);
        send_frame("4," + offset, memory.get());
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, false));
        send_frame("4," + offset, ro.get());
        CHECK(feed.frame(c, use, false));
        CHECK_EQ(json::integer(json::field(reply(peer.get()).get(), "scene")), 0);
        const auto registered = [&](int id, bool add, int stride = 4) {
            send_frame(std::to_string(stride) + "," + offset + "," + std::to_string(id) +
                           (add ? ",0" : ",-1"),
                       add ? ro.get() : -1);
        };
        for (int id = 1; id <= 65; ++id) {
            if (id == 65) {
                registered(1, false);
                CHECK(feed.frame(c, use, false) && seen == retained);
                reply(peer.get());
            }
            registered(id, true);
            CHECK(feed.frame(c, use, false));
            CHECK_EQ(json::integer(json::field(reply(peer.get()).get(), "release")), seq);
            if (id == 1)
                retained = seen;
            if (id == 2)
                evicted = seen;
        }
        unsigned char mapped;
        CHECK(mincore(const_cast<uint8_t *>(evicted), 1, &mapped) < 0 && errno == ENOMEM);
        registered(2, false);
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, true));
        registered(1, false, 5);
        CHECK_THROWS(std::invalid_argument, feed.frame(c, use, true));
        CHECK(feed.scene(true));
        CHECK_EQ(json::integer(json::field(reply(peer.get()).get(), "scene")), 1);
    }
    unsigned char mapped;
    CHECK(mincore(const_cast<uint8_t *>(retained), 1, &mapped) < 0 && errno == ENOMEM);
    CHECK_EQ(ct::test::fd_count(), open_before);
}

TEST(optical_worker, led_solutions_streak_and_ambiguity) {
    const auto c = cameras();
    const Exposure dark(c);
    for (unsigned mask : {3, 5, 6, 9, 10, 12, 15}) {
        LedTracker tracker(c);
        baseline(tracker, dark.views);
        Exposure images(c, mask);
        images.point(Led);
        const auto fix = track(tracker, images.views);
        CHECK(fix && distance(fix->point, Led) < .008 && fix->views == __builtin_popcount(mask));
    }
    LedTracker tracker(c);
    baseline(tracker, dark.views);
    Exposure images(c, 7);
    images.point(Led);
    Exposure outlier(c, 8);
    outlier.pixel(3, 5, 12, 220);
    images.views[3] = outlier.views[3];
    auto fix = track(tracker, images.views);
    CHECK(fix && fix->views == 3 && distance(fix->point, Led) < .008);
    CHECK(!tracker.update(2.09, Exposure(c, 1).views, true));
    CHECK(!tracker.update(2.3, {}, true));
    CHECK(!tracker.update(2.33, images.views, true));
    CHECK(!tracker.update(2.36, images.views, true));
    CHECK(tracker.update(2.39, images.views, true));

    Exposure ambiguous(c);
    ambiguous.point(Led);
    ambiguous.point({.16, -.09, .54});
    tracker.reset();
    baseline(tracker, dark.views);
    CHECK(!track(tracker, ambiguous.views));
}

TEST(optical_worker, led_roi_dark_dimming_and_bearing) {
    const auto c = cameras(960, 720, 400);
    Exposure images(c), dark(c);
    images.point(Led);
    LedTracker tracker(c);
    baseline(tracker, dark.views);
    for (size_t i = 0; i < 4; ++i)
        for (int y = 0; y < 70; ++y)
            std::fill_n(images.bytes[i].data() + y * images.views[i].stride, 70, 220);
    const auto near = track(tracker, images.views, Led);
    CHECK(near && distance(near->point, Led) < .005);
    for (size_t i = 0; i < 4; ++i)
        for (int y = 0; y < 70; ++y)
            std::fill_n(images.bytes[i].data() + y * images.views[i].stride, 70, 25);
    for (const auto &[t, shift] :
         {std::pair{2.09, Vector3{.55, 0, 0}}, std::pair{2.12, Vector3{2, 0, -.42}}}) {
        const auto fallback = tracker.update(t, images.views, true, add(Led, shift));
        CHECK(fallback && distance(fallback->point, Led) < .005);
    }
    const auto crop = *roi(images.views[0], {480, 360});
    const auto inner = isolated_bounds(images.views[0], crop);
    CHECK(crop.right - crop.left == 321 && inner.left == 385 && inner.right == 576);
    CHECK(!roi(images.views[0], {-81, 360}) && roi(images.views[0], {-80, 360}));

    const auto moved = add(Led, {.15, -.02, 0});
    Exposure weak(c, 6), single(c, 2);
    weak.point(moved, 83);
    single.point(moved, 83);
    CHECK(!tracker.update(2.15, single.views, true, moved));
    CHECK(tracker.bearing &&
          norm(cross(subtract(moved, tracker.bearing->origin), tracker.bearing->direction)) < .003);
    CHECK(tracker.update(2.18, weak.views, true, moved) && !tracker.bearing);
    CHECK(!tracker.update(2.21, weak.views, true));

    tracker.reset();
    baseline(tracker, images.views);
    CHECK(!track(tracker, images.views));
    const auto before = subtract(moved, {.08, 0, 0});
    for (uint8_t brightness : {25, 83}) {
        tracker.reset();
        Exposure off(c, 6);
        off.point(before, brightness);
        baseline(tracker, off.views, before, true);
        CHECK(bool(track(tracker, weak.views, moved, true)) == (brightness == 25));
    }
    tracker.reset();
    baseline(tracker, dark.views);
    Exposure wake(c);
    const auto real_led = add(Led, {.17, 0, 0});
    wake.point(real_led);
    for (size_t i = 0; i < 2; ++i) {
        const auto p = c[i].project(Led);
        wake.pixel(i, std::nearbyint(p[0]), std::nearbyint(p[1]), 220);
    }
    const auto recovered = track(tracker, wake.views, Led, true);
    CHECK(recovered && distance(recovered->point, real_led) < .005);
}

TEST(optical_worker, centroid_and_kannala_brandt_precision) {
    const auto c = cameras(230, 220);
    Exposure image(c, 1);
    image.pixel(0, 215, 200, 180);
    image.pixel(0, 216, 201, 240);
    const auto bright = centroids(image.views[0], {0, 0, 230, 220});
    CHECK_EQ(bright.size, 1U);
    CHECK_NEAR(bright.values[0][0], 215 + 240. / 420, 1e-12);
    CHECK_NEAR(bright.values[0][1], 200 + 240. / 420, 1e-12);
    auto camera = c[0];
    for (auto k : {std::array{.05, -.004, 0., 0.}, std::array{.22, .03, .01, .005},
                   std::array{-.12, .004, 0., 0.},
                   std::array{-.11175013333559036, .17656682431697845, -.08423992246389389,
                              .009321467950940132}}) {
        camera.distortion = k;
        for (int i = 0; i < 1200; ++i) {
            const double radius = 2.2 * i / 1199;
            double lo = 0, hi = std::acos(0.);
            for (int step = 0; step < 24; ++step) {
                const double mid = (lo + hi) / 2, t = mid * mid;
                const double distorted =
                    mid * (1 + t * (k[0] + t * (k[1] + t * (k[2] + t * k[3]))));
                (distorted < radius ? lo : hi) = mid;
            }
            const double expected = (lo + hi) / 2;
            const auto ray =
                camera.direction({camera.center[0] + radius * camera.focal[0], camera.center[1]});
            CHECK(bool(ray) == (expected < std::acos(0.) - 1e-6));
            if (ray)
                CHECK_NEAR(std::atan2(std::abs((*ray)[0]), (*ray)[2]), expected, 1e-7);
        }
    }
}

TEST(optical_worker, palm_geometry_and_consistency) {
    const auto c = cameras(64, 64, 32);
    const Calibration cal{c, {{{1, 0, 0}, {0, -1, 0}, {0, 0, -1}}}, {}};
    const Vector3 led{0, 0, .45}, up{0, 1, 0};
    const Gravity gravity{up, up};
    Landmarks left, right, points;
    for (size_t i = 0; i < points.size(); ++i) {
        points[i] = {.01 * i, .03, .45 + .01 * i};
        left[i] = subtract(points[i], c[0].origin);
        right[i] = subtract(points[i], c[1].origin);
    }
    const auto fit = palm_stereo(c, left, right);
    CHECK(fit && !palm_stereo(c, left, left));
    for (size_t i = 0; i < points.size(); ++i) {
        CHECK(distance(points[i], (*fit)[i]) < 1e-9);
        left[i] = scale(left[i], -1);
        right[i] = scale(right[i], -1);
    }
    CHECK(!palm_stereo(c, left, right));

    const double s = std::sin(.61), t = std::cos(.61);
    const Basis expected{{{t, 0, -s}, up, {s, 0, t}}};
    for (int side : {-1, 1}) {
        const auto palm = add(led, world(expected, {side * .095, -.015, .075}));
        const auto l = side < 0 ? std::optional<Vector3>(palm) : std::nullopt;
        const auto r = side > 0 ? std::optional<Vector3>(palm) : std::nullopt;
        CHECK(!palm_rotation(led, l, r, {}));
        const auto basis = palm_rotation(led, l, r, gravity);
        CHECK(basis);
        for (size_t i = 0; i < expected.size(); ++i)
            CHECK(distance((*basis)[i], expected[i]) < 1e-8);
    }

    PalmBootstrap tracker(cal);
    const auto pose = [&] { return expected; };
    for (const auto &[time, ir, point, seed] : {std::tuple{.01, .01, std::optional{led}, false},
                                                {.02, .01, led, false},
                                                {.04, .04, led, false},
                                                {.07, .07, led, true},
                                                {.10, .07, led, false},
                                                {.13, .13, led, false},
                                                {.16, -double(INFINITY), std::nullopt, false},
                                                {.19, .19, led, false},
                                                {.22, .22, led, false},
                                                {.25, .25, led, true},
                                                {1., 1., led, false},
                                                {1.15, 1.15, led, false},
                                                {1.50, 1.50, led, false},
                                                {1.65, 1.65, add(led, {.12, 0, 0}), false},
                                                {1.80, 1.80, add(led, {.12, 0, 0}), false},
                                                {1.95, 1.95, add(led, {.12, 0, 0}), true}})
        CHECK(bool(tracker.consistent(time, ir, point, pose)) == seed);

    CHECK_EQ(sample_gray({reinterpret_cast<const uint8_t *>("\x00\x40\x80\xff"), 2, 2, 2}, -.1, 0),
             127);
    std::array<uint8_t, 16> gray{0, 40, 80, 120, 10, 50, 90, 130, 20, 60, 100, 140};
    CHECK_EQ(sample_gray({gray.data(), 3, 3, 4}, .25, .5), 15);
}

TEST(optical_worker, palm_task_waits_for_seed_and_completes_without_camera_frames) {
    const auto c = cameras(64, 64, 42);
    const Calibration cal{c, {{{1, 0, 0}, {0, -1, 0}, {0, 0, -1}}}, {}};
    const Vector3 led{0, 0, .45}, up{0, 1, 0};
    std::vector<uint8_t> texture(64 * 64), blank(texture.size());
    for (size_t i = 0; i < texture.size(); ++i)
        texture[i] = (i * 43 + i / 64 * 17) % 256;
    PalmBootstrap tracker(cal);
    for (int side : {0, 1}) {
        Images images{};
        for (int eye : {0, 1})
            images[eye] = {(side == eye ? blank : texture).data(), 64, 64, 64};
        CHECK(!tracker.update(1 + .03 * side, 1 + .03 * side, led, images, {}, [](const auto &) {
            CHECK(false);
            return PalmFeatures{};
        }));
    }

    int calls = 0, closed = 0;
    PalmTask task(
        cal,
        [&](const PalmCrops &) {
            const int call = calls++ % 5;
            PalmFeatures result{};
            if (call < 3)
                return result;
            const double x = .065 + (call == 4 ? .085 * .31 : 0);
            const double y = .032 - (call == 4 ? .065 * .31 : 0);
            for (size_t eye = 0; eye < 2; ++eye)
                for (int i = 0; i < 6; ++i) {
                    const Vector3 point{.095 + .035 * (i - 2.5), -.015, .525};
                    const auto ray =
                        add(c[eye].origin, scale(subtract(point, c[eye].origin), .45 / .525));
                    result[0][eye][17 + i] = {float((ray[0] - x) / .155),
                                              float((ray[1] - y) / .155), 0};
                    result[1][eye][17 + i] = {.01f, .01f, 0};
                }
            return result;
        },
        [&] { ++closed; });
    CHECK(!task.pending() && calls == 0 && closed == 0);
    for (int i = 0; i < 3; ++i) {
        const double t = 2 + i * .03;
        task.submit({t, t, led, Gravity{up, up}, {texture, texture}});
        CHECK(task.pending());
        pollfd wake{task.fd(), POLLIN, 0};
        CHECK_EQ(poll(&wake, 1, 2000), 1);
        const auto seed = task.harvest(t + .02, true);
        CHECK(!task.pending() && bool(seed) == (i == 2));
        if (seed)
            CHECK(distance(seed->led, led) < 1e-9 && distance(seed->rotation[0], {1, 0, 0}) < 1e-6);
    }
    task.stop();
    CHECK_EQ(calls, 15);
    CHECK_EQ(closed, 1);
    CHECK(!task.harvest(2.2, true));
}

TEST(optical_worker, process_retries_negotiates_and_rearms_after_ir_stall) {
    const ct::test::TempDir dir("/tmp/cu-camera");
    const auto *old = getenv("XDG_RUNTIME_DIR");
    struct Environment {
        std::optional<std::string> value;
        ~Environment() {
            if (value)
                setenv("XDG_RUNTIME_DIR", value->c_str(), 1);
            else
                unsetenv("XDG_RUNTIME_DIR");
        }
    } environment{old ? std::optional<std::string>(old) : std::nullopt};
    CHECK_EQ(setenv("XDG_RUNTIME_DIR", dir.path.c_str(), 1), 0);
    const auto executable = std::filesystem::read_symlink("/proc/self/exe").parent_path() /
                            "optical/frame_optical_worker";
    ChildProcess worker({executable.string(), "HEADSET"}, dir.path);
    const auto events = [&](std::string_view expected, double timeout = 2.) {
        const double end = monotonic_time() + timeout;
        do {
            for (const auto &message : worker.poll()) {
                const auto op = json::string(json::field(message.get(), "op"));
                if (op == expected)
                    return;
                CHECK(op == "waiting");
            }
            sleep_for(.01);
        } while (monotonic_time() < end);
        CHECK(false && "worker event timed out");
    };
    events("waiting", 4);
    const FileDescriptor listener(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
    sockaddr_un address{AF_UNIX, {}};
    const auto path = (dir.path / "controller-utils-camera.sock").string();
    CHECK(path.size() < sizeof(address.sun_path));
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    CHECK_EQ(bind(listener.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    CHECK_EQ(listen(listener.get(), 0), 0);
    const FileDescriptor abandoned(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
    CHECK_EQ(connect(abandoned.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    const auto accept = [&] {
        pollfd ready{listener.get(), POLLIN, 0};
        CHECK_EQ(poll(&ready, 1, 2000), 1);
        FileDescriptor peer(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC));
        CHECK(peer);
        return peer;
    };
    {
        const auto backlog = accept();
        const auto dropped_before_calibration = accept();
    }
    const auto peer = accept();
    packet(peer.get(), profile());
    const FileDescriptor buffer(memfd_create("front-stereo", MFD_ALLOW_SEALING | MFD_CLOEXEC));
    CHECK(buffer);
    CHECK_EQ(ftruncate(buffer.get(), 1056 * 1024), 0);
    CHECK_EQ(fcntl(buffer.get(), F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE), 0);
    const auto control = [&](const char *name, int value) {
        pollfd input{peer.get(), POLLIN, 0};
        CHECK_EQ(poll(&input, 1, 2000), 1);
        CHECK_EQ(json::integer(json::field(reply(peer.get()).get(), name)), value);
    };
    int sequence = 0;
    const auto frame = [&](const char *exposure = "ir", double lag = 0) {
        const auto header = "{\"seq\":" + std::to_string(++sequence) +
                            ",\"time\":" + std::to_string(raw_time() - lag) + ",\"exposure\":\"" +
                            exposure +
                            "\",\"scene_control\":1,\"views\":[[\"0\",1056],[\"1\",1056]]}";
        packet(peer.get(), header, buffer.get(), buffer.get());
        control("release", sequence);
    };
    frame("scene");
    frame("ir", .5);
    CHECK(worker.poll().empty());
    frame();
    events("ready");
    worker.send("{\"op\":\"dark\",\"time\":" + std::to_string(raw_time() - .01) + "}\n");
    frame();
    sleep_for(.51);
    for (int i = 0; i < 4; ++i)
        frame();
    events("light");
    worker.send("{\"op\":\"request_ready\"}\n");
    events("ready");
    worker.send("{\"op\":\"resume\"}\n{\"op\":\"sample\",\"time\":1,\"up\":false}\n");
    control("scene", 0);
    worker.send("{\"op\":\"reacquire\"}\n");
    control("scene", 1);

    for (int i = 0; i < 4; ++i) {
        sleep_for(.9);
        worker.send("{\"op\":\"sample\",\"time\":1}\n");
        frame(i % 2 ? "ir" : "scene", .5);
    }
    events("disconnected", 3);
    CHECK(worker.close("{\"op\":\"stop\"}\n", 2).empty());
    CHECK_EQ(worker.exit_status(), 0);

    ChildProcess preflight({executable.string(), "--check-calibration", "-"}, dir.path);
    CHECK(preflight.close(profile()).empty());
    CHECK_EQ(preflight.exit_status(), 0);
}
