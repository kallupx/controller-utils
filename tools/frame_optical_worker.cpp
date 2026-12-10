#include "frame_optical_core.h"
#include "platform/linux/files.h"
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

namespace {
using namespace ct;
using namespace ct::frame;
using namespace ct::json;
namespace fs = std::filesystem;
constexpr char PalmModel[] =
    "/opt/steamvr/drivers/cv/resources/minControllerFeatureNNModel/K2V3/"
    "2024-12-13_16-02_StereoSQRT2-half-WithLongSleevesSynthetic_ch199_partial_AU_WU.onnx";
constexpr char MissingDevices[] =
    "SteamOS camera devices are missing. Restart Frame and check its own passthrough.";
volatile std::sig_atomic_t stopped = 0;
void stop(int) {
    stopped = 1;
}

Value event(const char *op) {
    Value result(json_object_new_object());
    set(result.get(), "op", op);
    return result;
}
void emit(Value message) {
    std::cout << encode(message.get()) << std::endl;
}
void emit(const char *op, std::string_view message = {}) {
    auto output = event(op);
    if (!message.empty())
        set(output.get(), "message", message);
    emit(std::move(output));
}
bool timely(double stamp) {
    const double age = raw_time() - stamp;
    return -.02 <= age && age <= .14;
}

class Debug {
    fs::path marker_;
    std::mutex mutex_;
    FileDescriptor peer_;

  public:
    explicit Debug(const fs::path &data) : marker_(data / "debug-capture.json") {}
    std::string capture() const {
        try {
            auto record = parse(read_file(marker_, 256));
            const auto id = string(field(record.get(), "id"));
            const auto stopped = integer(field(record.get(), "stopped"));
            if (boolean(field(record.get(), "recording")) && stopped >= 0 &&
                stopped < 100000000000000000LL && !id.empty() && id.size() <= 17 &&
                id.find_first_not_of("0123456789") == std::string::npos)
                return id;
        } catch (const std::exception &) {
        }
        return {};
    }
    void send(const std::string &id, std::string line) {
        if (id.empty())
            return;
        const std::lock_guard lock(mutex_);
        if (!peer_)
            peer_.reset(socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        if (!peer_)
            return;
        line.resize(std::min<size_t>(600, line.size()));
        std::replace_if(line.begin(), line.end(), [](unsigned char c) { return c < ' '; }, ' ');
        const std::string packet = "SYSLOG_IDENTIFIER=controller-utils-debug\nCU_CAPTURE_ID=" + id +
                                   "\nPRIORITY=6\nMESSAGE=" + line + "\n";
        const sockaddr_un journal{AF_UNIX, "/run/systemd/journal/socket"};
        sendto(peer_.get(), packet.data(), packet.size(), MSG_NOSIGNAL,
               reinterpret_cast<const sockaddr *>(&journal), sizeof(journal));
    }
    void record(std::string line) {
        send(capture(), std::move(line));
    }
};

class PalmProcess {
    std::string program_;
    Debug &debug_;
    std::mutex mutex_;
    pid_t pid_ = -1;
    FileDescriptor channel_;
    bool stopped_ = false;

    void start() {
        int fds[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) < 0)
            throw std::system_error(errno, std::generic_category(), "Opening palm helper socket");
        FileDescriptor parent(fds[0]), child(fds[1]);
        parent = above_stdio(parent.release());
        child = above_stdio(child.release());
        posix_spawn_file_actions_t actions;
        auto error = posix_spawn_file_actions_init(&actions);
        if (!error) {
            error = posix_spawn_file_actions_adddup2(&actions, child.get(), STDIN_FILENO);
            if (!error)
                error = posix_spawn_file_actions_adddup2(&actions, child.get(), STDOUT_FILENO);
            if (!error)
                error = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
            char *args[]{program_.data(), const_cast<char *>(PalmModel), nullptr};
            if (!error)
                error = posix_spawn(&pid_, program_.c_str(), &actions, nullptr, args, environ);
            posix_spawn_file_actions_destroy(&actions);
        }
        if (error) {
            pid_ = -1;
            throw std::system_error(error, std::generic_category(), "Starting palm helper");
        }
        channel_ = std::move(parent);
        debug_.record("Palm helper started");
    }

  public:
    PalmProcess(const fs::path &optical, Debug &debug)
        : program_((optical / "frame_palm_inference").string()), debug_(debug) {}
    ~PalmProcess() {
        interrupt();
        close();
    }
    void enable() {
        const std::lock_guard lock(mutex_);
        stopped_ = false;
    }
    void interrupt() {
        const std::lock_guard lock(mutex_);
        stopped_ = true;
        if (channel_)
            shutdown(channel_.get(), SHUT_RDWR);
        if (pid_ >= 0) {
            kill(pid_, SIGKILL);
            while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
        }
    }
    void close() {
        const std::lock_guard lock(mutex_);
        channel_.reset();
    }
    PalmFeatures infer(const PalmCrops &crops) {
        int fd;
        {
            const std::lock_guard lock(mutex_);
            if (stopped_)
                return {};
            if (pid_ < 0)
                start();
            fd = channel_.get();
        }
        PalmFeatures result;
        const auto transfer = [&](const void *bytes, size_t size, bool writing) {
            auto *pos = static_cast<const char *>(bytes);
            while (size) {
                const auto n = writing ? send(fd, pos, size, MSG_NOSIGNAL)
                                       : read(fd, const_cast<char *>(pos), size);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0) {
                    interrupt();
                    close();
                    throw std::runtime_error("Palm inference stopped before both results arrived");
                }
                pos += n;
                size -= n;
            }
        };
        transfer(&crops, sizeof(crops), true);
        transfer(&result, sizeof(result), false);
        return result;
    }
};

struct Session {
    Calibration cal;
    LedTracker led{cal.cameras};
    PalmProcess process;
    PalmTask palm{cal, [this](const PalmCrops &input) { return process.infer(input); },
                  [this] { process.interrupt(); }};
    Debug &debug;
    bool seeded = false, needs_seed = true, resume = false, lit_requested = false, reset = false;
    std::optional<double> dark, first_ir, enabled;
    double retry = 0, next_palm_log = 0;
    std::optional<std::pair<double, Vector3>> fix;
    std::deque<std::pair<double, Vector3>> priors;
    std::deque<std::pair<double, Gravity>> gravity;
    PalmJob scene;

    Session(Calibration calibration, const fs::path &optical, Debug &log)
        : cal(std::move(calibration)), process(optical, log), debug(log) {}
    void aligned() {
        palm.stop();
        process.close();
        seeded = true;
        needs_seed = resume = false;
        scene = {};
        gravity.clear();
    }
    void command(json_object *msg, const std::string &op) {
        if (op == "sample") {
            const double time = number(field(msg, "time"));
            if (auto *up = needs_seed ? find(msg, "up") : nullptr) {
                if (array_size(up) != 2)
                    throw std::invalid_argument("Expected head and body up vectors");
                if (gravity.size() == 128)
                    gravity.pop_front();
                gravity.emplace_back(time, Gravity{world(cal.head, numbers<3>(item(up, 0))),
                                                   numbers<3>(item(up, 1))});
            }
            if (auto *prior = find(msg, "prior")) {
                if (array_size(prior) != 3)
                    return;
                if (priors.size() == 12)
                    priors.pop_front();
                priors.emplace_back(time, world(cal.head, subtract(numbers<3>(prior), cal.offset)));
            }
        } else if (op == "dark") {
            debug.record("Controller LED off for baseline");
            dark = number(field(msg, "time"));
        } else if (op == "lit") {
            debug.record("Controller LED on");
            enabled = number(field(msg, "time"));
        } else if (op == "request_ready") {
            dark.reset();
            first_ir.reset();
            enabled.reset();
            lit_requested = false;
            led.reset();
            emit("ready");
        } else if (op == "reacquire") {
            needs_seed = reset = true;
            resume = false;
            scene.time = 0;
        } else if (op == "resume" || op == "aligned") {
            aligned();
        } else if (op == "check_resume") {
            resume = true;
        } else {
            throw std::invalid_argument("Unknown session message");
        }
    }
    Vector3 point(Vector3 at) const {
        return add(local(cal.head, at), cal.offset);
    }
    Value exposure(bool ir, double time, const Images &images, bool &light) {
        Value output;
        if (!dark || time < *dark ||
            (lit_requested && (!timely(time) || (ir && (!enabled || time < *enabled)))))
            return output;
        if (ir) {
            if (!first_ir)
                first_ir = time;
            std::optional<Vector3> prior;
            if (!priors.empty() &&
                (resume || (seeded && fix && 0 <= time - fix->first && time - fix->first < .8))) {
                const auto closest = std::min_element(
                    priors.begin(), priors.end(), [&](const auto &a, const auto &b) {
                        return std::abs(time - a.first) < std::abs(time - b.first);
                    });
                if (std::abs(time - closest->first) < .045)
                    prior = closest->second;
            }
            const auto led_fix = led.update(time, images, enabled && time >= *enabled, prior,
                                            resume && prior.has_value());
            if (!lit_requested && time - *first_ir > .5 && led.baseline_views() >= 2) {
                lit_requested = light = true;
            }
            if (led_fix) {
                fix = {time, led_fix->point};
                if ((seeded || resume) && timely(time)) {
                    output = event("led");
                    set(output.get(), "time", time);
                    set(output.get(), "point", Value(value(point(led_fix->point))));
                    set(output.get(), "views", led_fix->views);
                }
            } else if (seeded && led.bearing && timely(time)) {
                output = event("bearing");
                set(output.get(), "time", time);
                set(output.get(), "origin", Value(value(point(led.bearing->origin))));
                set(output.get(), "direction",
                    Value(value(local(cal.head, led.bearing->direction))));
            }
        } else if (needs_seed && images[0] && images[1]) {
            // Inference can outlive the camera lease.
            scene.time = time;
            for (size_t i = 0; i < scene.images.size(); ++i) {
                const auto image = images[i];
                auto &copy = scene.images[i];
                copy.resize(size_t(image.width) * image.height);
                for (int y = 0; y < image.height; ++y)
                    std::memcpy(copy.data() + y * image.width, image.row(y), image.width);
            }
        }
        if (needs_seed && scene.time && fix && !palm.pending() && timely(scene.time) &&
            std::abs(scene.time - fix->first) <= .020 && monotonic_time() >= retry) {
            const auto up = std::find_if(gravity.rbegin(), gravity.rend(), [&](const auto &sample) {
                return 0 <= scene.time - sample.first && scene.time - sample.first < .06;
            });
            scene.gravity =
                up != gravity.rend() ? std::optional<Gravity>(up->second) : std::nullopt;
            scene.ir = fix->first;
            scene.led = fix->second;
            scene.reset = std::exchange(reset, false);
            const bool was_reset = scene.reset;
            try {
                process.enable();
                palm.submit(std::exchange(scene, {}));
            } catch (const std::system_error &error) {
                reset |= was_reset;
                retry_palm(error);
            }
        }
        return output;
    }
    void retry_palm(const std::system_error &error) {
        if (error.code().value() != EAGAIN)
            throw;
        const double now = monotonic_time();
        retry = now + .25;
        if (now >= next_palm_log) {
            debug.record("Palm helper launch failed: " + std::string(error.what()));
            next_palm_log = now + 10;
        }
    }
    void harvest() {
        std::optional<PalmPose> pose;
        try {
            pose = palm.harvest(raw_time(), needs_seed && !reset);
        } catch (const std::system_error &error) {
            retry_palm(error);
        }
        if (!pose)
            return;
        aligned();
        const auto at = point(pose->led);
        RigidPose transform;
        for (size_t i = 0; i < 3; ++i) {
            const auto row = local(pose->rotation, cal.head[i]);
            std::copy(row.begin(), row.end(), transform.begin() + 4 * i);
            transform[4 * i + 3] = at[i];
        }
        auto output = event("seed");
        set(output.get(), "time", pose->time);
        set(output.get(), "transform", Value(value(transform)));
        debug.record("Camera seed");
        emit(std::move(output));
    }
};

FileDescriptor connect_camera() {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const auto path = (runtime ? std::string(runtime) : "/run/user/" + std::to_string(getuid())) +
                      "/controller-utils-camera.sock";
    sockaddr_un address{AF_UNIX, {}};
    if (path.size() >= sizeof(address.sun_path))
        throw std::invalid_argument("Camera socket path is too long");
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    FileDescriptor socket_fd(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (socket_fd &&
        connect(socket_fd.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0)
        return socket_fd;
    const int error = errno;
    if (error != ENOENT && error != ECONNREFUSED && error != EAGAIN && error != EINTR)
        throw std::system_error(error, std::generic_category(), "Connecting to camera provider");
    return {};
}
std::string waiting(bool connected, bool configured) {
    std::error_code error;
    fs::directory_iterator first("/sys/class/video4linux", error), end;
    if (!error && std::none_of(first, end, [](const auto &entry) {
            return entry.path().filename().string().find("v4l-subdev") == 0;
        }))
        return MissingDevices;
    if (configured)
        return "Waiting for infrared images from Frame's tracking cameras.";
    if (connected)
        return "Waiting for SteamVR camera calibration. Put Frame on to wake it.";
    return "Waiting for SteamVR to share its tracking cameras. Put Frame on or restart SteamVR.";
}

void run(std::string_view headset, const fs::path &optical, Debug &debug) {
    std::unique_ptr<CameraFeed> feed;
    std::optional<Calibration> calibration;
    std::optional<Session> session;
    std::string input, notice, capture, strides;
    std::optional<double> dark;
    int ir = 0, scene = 0, stale = 0, fixes = 0, rejected_ir = 0;
    double ir_age = INFINITY;
    const double start = monotonic_time();
    double next_connect = start, next_notice = start + 2, heartbeat = start, last_ir = start;
    double stats = start, next_error_log = start;
    bool disconnected = false;
    auto parser = tokener();
    debug.record("Camera worker starting");
    while (!stopped) {
        const double now = monotonic_time();
        if (!disconnected && !feed && now >= next_connect) {
            next_connect = now + .1;
            if (auto socket = connect_camera())
                feed = std::make_unique<CameraFeed>(std::move(socket));
            else if (now >= next_error_log) {
                debug.record("Connecting to camera provider: waiting for socket");
                next_error_log = now + 10;
            }
        }
        if (!session && !disconnected && now >= next_notice) {
            next_notice = now + 2;
            auto message = waiting(bool(feed), calibration.has_value());
            if (message != notice) {
                notice = message;
                debug.record("Camera waiting " + notice);
                emit("waiting", notice);
            }
        }
        std::array<pollfd, 3> fds{{{STDIN_FILENO, POLLIN, 0},
                                   {session ? session->palm.fd() : -1, POLLIN, 0},
                                   {feed ? feed->fd() : -1, POLLIN, 0}}};
        if (poll(fds.data(), fds.size(), session ? 50 : 100) < 0) {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::generic_category(), "Polling camera worker");
        }
        if (stopped)
            break;
        if (fds[0].revents) {
            char chunk[16384];
            const auto size = read(STDIN_FILENO, chunk, sizeof(chunk));
            if (size < 0 && errno == EINTR)
                continue;
            if (size <= 0)
                break;
            input.append(chunk, size);
            size_t first = 0;
            for (size_t end; (end = input.find('\n', first)) != std::string::npos;
                 first = end + 1) {
                const auto msg =
                    parse(parser.get(), std::string_view(input).substr(first, end - first),
                          sizeof(chunk));
                const auto op = string(field(msg.get(), "op"));
                if (op == "stop")
                    return;
                if (session)
                    session->command(msg.get(), op);
                else if (op == "dark")
                    dark = number(field(msg.get(), "time"));
                else if (op != "sample" && op != "lit" && op != "reacquire" &&
                         op != "request_ready" && op != "resume" && op != "aligned" &&
                         op != "check_resume")
                    throw std::invalid_argument("Unknown session message");
                heartbeat = monotonic_time();
            }
            input.erase(0, first);
            if (input.size() > sizeof(chunk))
                throw std::invalid_argument("Session message too large");
        }

        bool live = true;
        if (session) {
            if (fds[1].revents)
                session->harvest();
            if (now - heartbeat > 4)
                throw std::runtime_error("Camera session heartbeat stopped");
            if (now - last_ir > 5) {
                debug.record("Camera stream stalled: no fresh IR for five seconds");
                live = false;
            } else {
                live = feed->scene(session->needs_seed);
            }
        }
        if (now - stats >= 5) {
            auto active = debug.capture();
            if (session && !capture.empty() && active == capture) {
                debug.send(capture,
                           "Camera " + std::to_string(now - stats) + "s ir=" + std::to_string(ir) +
                               " scene=" + std::to_string(scene) +
                               " stale=" + std::to_string(stale) +
                               " ir_row_bytes=" + (strides.empty() ? "none" : strides) +
                               " baseline_views=" + std::to_string(session->led.baseline_views()) +
                               " led_fixes=" + std::to_string(fixes) +
                               " lit=" + std::to_string(session->enabled.has_value()) +
                               " palm_streak=" + std::to_string(session->palm.streak()) +
                               " aligned=" + std::to_string(session->seeded));
            } else if (!session && calibration) {
                debug.send(active,
                           "Camera startup scene=" + std::to_string(scene) +
                               " rejected_ir=" + std::to_string(rejected_ir) + " last_ir_age_ms=" +
                               (std::isfinite(ir_age) ? std::to_string(std::lround(ir_age * 1000))
                                                      : "none"));
            }
            capture = std::move(active);
            stats = now;
            ir = scene = stale = fixes = rejected_ir = 0;
            strides.clear();
        }
        if (live && fds[2].revents) {
            if (!calibration) {
                calibration = feed->handshake(headset);
                live = calibration.has_value();
                if (live) {
                    stats = monotonic_time();
                    scene = rejected_ir = 0;
                    ir_age = INFINITY;
                    debug.record("Camera calibration accepted views=4");
                }
            } else if (!session) {
                size_t views = 0;
                live = feed->frame(
                    calibration->cameras,
                    [&](bool infrared, double time, const Images &images) {
                        if (!infrared)
                            ++scene;
                        else {
                            ir_age = raw_time() - time;
                            if (-.02 <= ir_age && ir_age <= .14)
                                views = std::count_if(images.begin(), images.end(),
                                                      [](Image image) { return bool(image); });
                            else
                                ++rejected_ir;
                        }
                    },
                    true);
                if (live && views) {
                    debug.record("First fresh camera IR views=" + std::to_string(views));
                    session.emplace(*calibration, optical, debug);
                    session->dark = dark;
                    capture = debug.capture();
                    last_ir = heartbeat = stats = monotonic_time();
                    scene = rejected_ir = 0;
                    debug.record("Camera ready");
                    emit("ready");
                }
            } else {
                Value output;
                bool light = false;
                live = feed->frame(
                    session->cal.cameras,
                    [&](bool infrared, double time, const Images &images) {
                        if (!timely(time)) {
                            ++stale;
                            return;
                        }
                        if (infrared) {
                            last_ir = monotonic_time();
                            if (!capture.empty() && !ir)
                                for (auto image : images)
                                    if (image)
                                        strides += (strides.empty() ? "" : ",") +
                                                   std::to_string(image.stride);
                            ++ir;
                        } else {
                            ++scene;
                        }
                        output = session->exposure(infrared, time, images, light);
                        if (infrared && session->fix && session->fix->first == time)
                            ++fixes;
                    },
                    session->needs_seed);
                if (live && light) {
                    debug.record("Camera light");
                    emit("light");
                }
                if (live && output)
                    emit(std::move(output));
            }
        }
        if (!live) {
            debug.record(session ? "Camera provider disconnected while streaming"
                                 : "Camera provider closed during startup");
            feed.reset();
            calibration.reset();
            if (session) {
                session.reset();
                disconnected = true;
                debug.record("Camera disconnected");
                emit("disconnected");
            }
        }
    }
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--check-calibration") {
        try {
            std::ifstream file;
            const bool standard_in = std::string_view(argv[2]) == "-";
            if (!standard_in)
                file.open(argv[2], std::ios::binary);
            auto &stream = standard_in ? std::cin : file;
            std::string bytes(131073, '\0');
            stream.read(bytes.data(), bytes.size());
            bytes.resize(stream.gcount());
            calibration(parse(bytes).get());
            return 0;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 2 || !*argv[1] || std::string_view(argv[1]) == "--check-calibration") {
        std::cerr << "Usage: frame_optical_worker HEADSET | --check-calibration FILE\n";
        return 2;
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    std::signal(SIGPIPE, SIG_IGN);
    const auto optical = fs::read_symlink("/proc/self/exe").parent_path();
    Debug debug(optical.parent_path().parent_path() / "app-data");
    try {
        run(argv[1], optical, debug);
    } catch (const std::exception &error) {
        debug.record("Camera worker failed: " + std::string(error.what()));
        emit("error", error.what());
        return 1;
    }
}
