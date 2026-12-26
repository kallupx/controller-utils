#include "platform/linux/resource.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <json-c/json.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <linux/videodev2.h>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <unordered_map>

namespace {
using ct::FileDescriptor;
using Ioctl = int (*)(int, unsigned long, ...);
Ioctl ioctl_next() {
    static auto next = reinterpret_cast<Ioctl>(dlsym(RTLD_NEXT, "ioctl"));
    return next;
}
using Close = int (*)(int);
Close close_next() {
    static auto next = reinterpret_cast<Close>(dlsym(RTLD_NEXT, "close"));
    return next;
}

thread_local bool inside_hook = false;
struct HookCall {
    HookCall() {
        inside_hook = true;
    }
    ~HookCall() {
        inside_hook = false;
    }
};

constexpr auto Capture = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
constexpr unsigned MinBuffers = 8;
constexpr double Tolerance = .001;
constexpr double TimerHz = 19200000.;
constexpr size_t FrontViews = 2;
constexpr size_t ViewCount = 4;
constexpr unsigned FrontMask = (1U << FrontViews) - 1;
constexpr unsigned AllMask = (1U << ViewCount) - 1;
constexpr size_t CacheSize = 64;
constexpr size_t MetadataSize = sizeof(uint64_t);

// The front pair defines an exposure. An upper view must fit the same 1 ms window.
constexpr unsigned synchronized_views(std::array<double, ViewCount> sof, unsigned required) {
    double first = std::min(sof[0], sof[1]), last = std::max(sof[0], sof[1]);
    if (!first || last - first > Tolerance)
        return 0;
    unsigned mask = FrontMask;
    for (size_t i = FrontViews; i < ViewCount; ++i) {
        const double low = std::min(first, sof[i]), high = std::max(last, sof[i]);
        if (sof[i] && high - low <= Tolerance) {
            mask |= 1U << i;
            first = low;
            last = high;
        }
    }
    return (mask & required) == required ? mask : 0;
}
static_assert(synchronized_views({1, 1, 1, 1}, AllMask) == AllMask);
static_assert(!synchronized_views({1, 1, 0, 1}, AllMask));
static_assert(synchronized_views({1, 1, 0, 1}, 1U << 3) == 0b1011);
static_assert(!synchronized_views({1, 1, 0, 1}, 1U << 2));
static_assert(synchronized_views({1, 1, 1.004, .996}, FrontMask) == FrontMask);
static_assert(!synchronized_views({1, 1, .9992, 1.0008}, AllMask));
static_assert(!synchronized_views({1, 1.004, 1, 1}, FrontMask));
static_assert(!synchronized_views({0, 1, 1, 1}, FrontMask));

enum class Exposure { Ignore, Ir, Scene };

// In 50/60 Hz lighting modes the scene follows IR by 21.62/24.95 ms respectively.
// At 60 Hz SLAM with 30 Hz controller IR, an extra scene frame sits 8.29 ms after IR and
// 16.67 ms before the next scene (15/20 ms at 50 Hz).
constexpr bool ir_gap(double seconds) {
    return seconds > .007 && seconds < .010;
}
constexpr bool short_gap(double seconds) {
    return seconds >= .0055 && seconds <= .0125;
}
constexpr bool fast_scene_gap(double seconds) {
    return seconds >= .013 && seconds <= .0185;
}
constexpr bool scene_gap(double seconds) {
    return seconds >= .0195 && seconds <= .026;
}
constexpr bool stock_ir_preceding_gap(double seconds) {
    return seconds >= .0195 && seconds <= .036;
}
static_assert(scene_gap(.021622) && scene_gap(.024955));
static_assert(!scene_gap(.008378) && !scene_gap(.030) && !scene_gap(1. / 30));

struct ExposureCadence {
    double last_sof = 0;
    double last_gap = 0;
    bool fast_scene = false;
    uint8_t stock_streak = 0;

    constexpr void reset_phase() {
        last_gap = 0;
        fast_scene = false;
        stock_streak = 0;
    }
    constexpr void reset() {
        last_sof = 0;
        reset_phase();
    }

    constexpr Exposure classify(double sof) {
        const double previous = last_sof;
        last_sof = sof;
        if (!previous || sof <= previous) {
            reset_phase();
            return Exposure::Ignore;
        }
        const double gap = sof - previous;
        if (gap > .050) {
            reset_phase();
            return Exposure::Ignore;
        }
        const double prev = last_gap;
        last_gap = gap;
        if (fast_scene_gap(gap)) {
            if (short_gap(prev)) {
                fast_scene = true;
                stock_streak = 0;
                return Exposure::Scene;
            }
            if (fast_scene)
                stock_streak = 0;
            return Exposure::Ignore;
        }
        if (ir_gap(gap)) {
            if (fast_scene_gap(prev)) {
                fast_scene = true;
                stock_streak = 0;
                return Exposure::Ir;
            }
            if (!fast_scene && stock_ir_preceding_gap(prev))
                return Exposure::Ir;
            return Exposure::Ignore;
        }
        if (scene_gap(gap) && short_gap(prev)) {
            if (fast_scene) {
                if (++stock_streak < 2)
                    return Exposure::Ignore;
                fast_scene = false;
                stock_streak = 0;
            }
            return Exposure::Scene;
        }
        return Exposure::Ignore;
    }
};

template <size_t N>
constexpr bool check_cadence(const std::array<double, N> &gaps,
                             const std::array<Exposure, N> &expected) {
    ExposureCadence cadence{};
    double sof = 10.;
    if (cadence.classify(sof) != Exposure::Ignore)
        return false;
    for (size_t i = 0; i < N; ++i) {
        sof += gaps[i];
        if (cadence.classify(sof) != expected[i])
            return false;
    }
    return true;
}

static_assert(check_cadence<6>({.008378, .024955, .008378, .024955, .008378, .024955},
                               {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Scene,
                                Exposure::Ir, Exposure::Scene}));
static_assert(check_cadence<6>({.021622, .008378, .021622, .008378, .030000, .008378},
                               {Exposure::Ignore, Exposure::Ir, Exposure::Scene, Exposure::Ir,
                                Exposure::Ignore, Exposure::Ir}));
static_assert(check_cadence<9>(
    {.008289, .016667, .008378, .008289, .016667, .008378, .008289, .016667, .008378},
    {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore, Exposure::Scene,
     Exposure::Ir, Exposure::Ignore, Exposure::Scene, Exposure::Ir}));
static_assert(check_cadence<6>({.006622, .015000, .008378, .006622, .015000, .008378},
                               {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                                Exposure::Scene, Exposure::Ir}));
static_assert(check_cadence<6>({.011622, .020000, .008378, .011622, .020000, .008378},
                               {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                                Exposure::Scene, Exposure::Ir}));
static_assert(
    check_cadence<8>({.008289, .016667, .008378, .008289, .025045, .008289, .016667, .008378},
                     {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                      Exposure::Ignore, Exposure::Ignore, Exposure::Scene, Exposure::Ir}));
static_assert(
    check_cadence<8>({.008289, .016667, .008378, .024955, .008378, .008289, .016667, .008378},
                     {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                      Exposure::Ignore, Exposure::Ignore, Exposure::Scene, Exposure::Ir}));
static_assert(check_cadence<7>({.008289, .016667, .008378, .033333, .008289, .016667, .008378},
                               {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                                Exposure::Ignore, Exposure::Scene, Exposure::Ir}));
static_assert(check_cadence<9>(
    {.008289, .016667, .008378, .008289, .016667, .016667, .016667, .008378, .008289},
    {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore, Exposure::Scene,
     Exposure::Ignore, Exposure::Ignore, Exposure::Ir, Exposure::Ignore}));
static_assert(check_cadence<4>({.016667, .008378, .008289, .016667},
                               {Exposure::Ignore, Exposure::Ir, Exposure::Ignore,
                                Exposure::Scene}));
static_assert(check_cadence<4>({.008378, .008289, .016667, .008378},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Scene,
                                Exposure::Ir}));
static_assert(check_cadence<6>({.024955, .008378, .033333, .024955, .008378, .024955},
                               {Exposure::Ignore, Exposure::Ir, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ir, Exposure::Scene}));
static_assert(check_cadence<14>({.008378, .024955, .008378, .008289, .016667, .008378, .024955,
                                 .008378, .024955, .008378, .500000, .008289, .016667, .008378},
                                {Exposure::Ignore, Exposure::Scene, Exposure::Ir, Exposure::Ignore,
                                 Exposure::Scene, Exposure::Ir, Exposure::Ignore, Exposure::Ignore,
                                 Exposure::Scene, Exposure::Ir, Exposure::Ignore, Exposure::Ignore,
                                 Exposure::Scene, Exposure::Ir}));
static_assert(check_cadence<4>({1. / 30, 1. / 30, 1. / 30, 1. / 30},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ignore}));
static_assert(check_cadence<4>({1. / 45, 1. / 45, 1. / 45, 1. / 45},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ignore}));
static_assert(check_cadence<4>({1. / 60, 1. / 60, 1. / 60, 1. / 60},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ignore}));
static_assert(check_cadence<4>({1. / 90, 1. / 90, 1. / 90, 1. / 90},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ignore}));
static_assert(check_cadence<4>({1. / 120, 1. / 120, 1. / 120, 1. / 120},
                               {Exposure::Ignore, Exposure::Ignore, Exposure::Ignore,
                                Exposure::Ignore}));

struct LumaPlane {
    uint32_t stride = 0, size = 0;

    constexpr bool fits(unsigned width, unsigned height, size_t capacity) const {
        return stride >= width && stride <= 8192 && size <= capacity && stride &&
               height <= size / stride;
    }
};

// Frame's CAMSS driver programs this layout independently of VIDIOC_G_FMT.bytesperline.
struct CamssPlaneLayout {
    uint32_t offset[4], stride[4], size[4];

    constexpr LumaPlane linear_luma() const {
        return offset[0] == 0 && !size[2] && !size[3] ? LumaPlane{stride[0], size[0]} : LumaPlane{};
    }
};
constexpr auto SetPlaneLayout = _IOW('V', BASE_VIDIOC_PRIVATE + 6, CamssPlaneLayout);
static_assert(CamssPlaneLayout{{0, 1179648}, {1152, 1152}, {1179648, 589824}}.linear_luma().fits(
    1056, 1024, 1769472));
static_assert(!LumaPlane{1152, 1056 * 1024}.fits(1056, 1024, 1769472));

struct CameraRoute {
    std::string_view grey, alternate;
    uint32_t alternate_format;

    constexpr uint32_t format(std::string_view node) const {
        if (node == grey)
            return V4L2_PIX_FMT_GREY;
        return node == alternate ? alternate_format : 0;
    }
};
constexpr CameraRoute SlamRight{"msm_vfe3_video0", "msm_vfe0_video0", V4L2_PIX_FMT_NV12};
constexpr CameraRoute SlamLeft{"msm_vfe4_video0", "msm_vfe1_video0", V4L2_PIX_FMT_NV12};
// Without FPGA interleaving, the 640x480 upper cameras can use the fronts' grayscale nodes.
constexpr CameraRoute UpperLeft{"msm_vfe2_video0", SlamLeft.grey, V4L2_PIX_FMT_GREY};
constexpr CameraRoute UpperRight{"msm_vfe2_video1", SlamRight.grey, V4L2_PIX_FMT_GREY};
static_assert(SlamRight.format("msm_vfe0_video0") == V4L2_PIX_FMT_NV12 &&
              SlamLeft.format("msm_vfe1_video0") == V4L2_PIX_FMT_NV12 &&
              SlamRight.format("msm_vfe3_video0") == V4L2_PIX_FMT_GREY &&
              SlamLeft.format("msm_vfe4_video0") == V4L2_PIX_FMT_GREY &&
              !SlamLeft.format("msm_vfe0_video0"));
static_assert(UpperLeft.format("msm_vfe2_video0") == V4L2_PIX_FMT_GREY &&
              UpperRight.format("msm_vfe2_video1") == V4L2_PIX_FMT_GREY &&
              UpperLeft.format("msm_vfe4_video0") == V4L2_PIX_FMT_GREY &&
              UpperRight.format("msm_vfe3_video0") == V4L2_PIX_FMT_GREY &&
              !UpperLeft.format("msm_vfe3_video0") && !UpperRight.format("msm_vfe4_video0"));

struct Identity {
    ino_t inode = 0;
    dev_t device = 0;

    static Identity of(const struct stat &entry) {
        return {entry.st_ino, entry.st_dev};
    }
    bool matches(const struct stat &entry) const {
        return inode == entry.st_ino && device == entry.st_dev;
    }
};

struct Metadata {
    std::atomic<int> fd{-1};
    Identity identity;
    void *bytes = MAP_FAILED;

    void reset() {
        if (bytes != MAP_FAILED)
            munmap(bytes, MetadataSize);
        bytes = MAP_FAILED;
        fd.store(-1, std::memory_order_relaxed);
    }

    ~Metadata() {
        reset();
    }
};

struct Camera {
    const char *name;
    CameraRoute route;
    unsigned width, height;
    size_t dma_size;
    std::string serial;
    std::atomic<int> device{-1}, retired{-1};
    ExposureCadence cadence{};
    std::optional<LumaPlane> isp_luma = std::nullopt;
    uint32_t stride = 0;
    std::array<Metadata, VIDEO_MAX_FRAME> metadata{};
    size_t next_metadata = 0;
    std::mutex stream{};
    uint64_t generation = 0, retired_generation = 0;
};

struct Backing {
    std::shared_ptr<FileDescriptor> file;
    Identity dma, source;
    uint64_t offset;
};

struct BufferKey {
    Identity source;
    uint64_t offset = 0;
    size_t size = 0;
    bool operator==(const BufferKey &other) const {
        return source.device == other.source.device && source.inode == other.source.inode &&
               offset == other.offset && size == other.size;
    }
};

struct View {
    std::shared_ptr<FileDescriptor> file;
    FileDescriptor dma;
    Identity identity;
    BufferKey key;
    uint32_t stride = 0;
    double sof = 0, time = 0;
    int device = -1;
    v4l2_buffer queue{};
    std::array<v4l2_plane, 2> planes{};
};

double clock_seconds(clockid_t clock) {
    timespec now{};
    clock_gettime(clock, &now);
    return now.tv_sec + now.tv_nsec * 1e-9;
}

bool sync_read(int dma, uint64_t phase) {
    dma_buf_sync request{DMA_BUF_SYNC_READ | phase};
    int result;
    do {
        result = ioctl_next()(dma, DMA_BUF_IOCTL_SYNC, &request);
    } while (result < 0 && (errno == EINTR || errno == EAGAIN));
    return result == 0;
}

double sof_time(Camera &camera, const v4l2_plane &metadata) {
    const int fd = metadata.m.fd;
    if (metadata.data_offset || metadata.bytesused < MetadataSize)
        return 0;
    auto entry =
        std::find_if(camera.metadata.begin(), camera.metadata.end(), [fd](const auto &item) {
            return item.fd.load(std::memory_order_relaxed) == fd;
        });
    struct stat identity{};
    if (fstat(fd, &identity) < 0) {
        if (entry != camera.metadata.end())
            entry->reset();
        return 0;
    }
    if (entry == camera.metadata.end()) {
        entry = std::find_if(camera.metadata.begin(), camera.metadata.end(),
                             [](const auto &item) { return item.bytes == MAP_FAILED; });
        if (entry == camera.metadata.end())
            entry = camera.metadata.begin() + camera.next_metadata++ % camera.metadata.size();
    }
    if (entry->bytes != MAP_FAILED &&
        (entry->fd.load(std::memory_order_relaxed) != fd || !entry->identity.matches(identity)))
        entry->reset();
    if (entry->bytes == MAP_FAILED) {
        entry->bytes = mmap(nullptr, MetadataSize, PROT_READ, MAP_SHARED, fd, 0);
        if (entry->bytes == MAP_FAILED)
            return 0;
        entry->identity = Identity::of(identity);
        entry->fd.store(fd, std::memory_order_relaxed);
    }
    if (!sync_read(fd, DMA_BUF_SYNC_START))
        return 0;
    uint64_t timestamp = 0;
    memcpy(&timestamp, entry->bytes, MetadataSize);
    const bool synced = sync_read(fd, DMA_BUF_SYNC_END);
    // Qualcomm CAMSS frame header stores the ISP SOF counter in bits 63:8.
    return synced && !(timestamp & 0xff) ? (timestamp >> 8) / TimerHz : 0;
}

double capture_time(const v4l2_buffer &buffer, double sof) {
    // The Frame's CAMSS VFE 880 dequeues with ktime_get_raw_ns().
    const double end = buffer.timestamp.tv_sec + buffer.timestamp.tv_usec * 1e-6;
    const double raw = clock_seconds(CLOCK_MONOTONIC_RAW);
    if (end < raw - .100 || end > raw + .002)
        return 0;
#if defined(__aarch64__)
    uint64_t counter;
    asm volatile("mrs %0, cntvct_el0" : "=r"(counter));
    const double start = raw + (sof - counter / TimerHz);
    if (start <= end + .002 && end - start <= .025)
        return start;
#else
    (void)sof;
#endif
    return end;
}

struct Group {
    std::array<View, ViewCount> views;
    uint64_t seq = 0;
};

struct Requeue {
    size_t camera;
    int device;
    uint64_t generation;
    v4l2_buffer buffer;
    std::array<v4l2_plane, 2> planes;
};

struct Requeues {
    // Only the lease and two pending groups can already have delayed QBUFs.
    std::array<Requeue, 3 * ViewCount> jobs;
    size_t count = 0;
};

struct Registration {
    BufferKey key;
    uint64_t id = 0, used = 0;
};

class CameraHook;
std::atomic<CameraHook *> active_hook{nullptr};

class CameraHook {
    using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
    std::mutex mutex;
    std::array<Camera, ViewCount> cameras{{
        {"slam_right", SlamRight, 1056, 1024, 1769472, {}},
        {"slam_left", SlamLeft, 1056, 1024, 1769472, {}},
        {"upper_left", UpperLeft, 640, 480, 462848, {}},
        {"upper_right", UpperRight, 640, 480, 462848, {}},
    }};
    std::unordered_map<int, Backing> backing;
    FileDescriptor lock, listener, reader, pidfd;
    std::string calibration, path;
    std::array<Group, 2> pending;
    Group leased;
    uint64_t sequence = 0;
    std::array<double, 2> last_published{};
    std::array<Registration, CacheSize> registered{};
    bool want_scene = true, cache_enabled = false;
    double next_accept = 0;

    [[nodiscard]] auto lock_streams() {
        return std::scoped_lock(cameras[0].stream, cameras[1].stream, cameras[2].stream,
                                cameras[3].stream);
    }

    bool camera_fd(int fd) const {
        return fd >= 0 && std::any_of(cameras.begin(), cameras.end(), [fd](const auto &camera) {
                   return camera.device.load() == fd || camera.retired.load() == fd;
               });
    }

    void clear(size_t index, View &view, Requeues &requeues) {
        if (view.dma)
            sync_read(view.dma.get(), DMA_BUF_SYNC_END);
        if (view.queue.length) {
            const auto &camera = cameras[index];
            const auto gen = view.device == camera.retired.load() ? camera.retired_generation
                                                                  : camera.generation;
            requeues.jobs[requeues.count++] = {index, view.device, gen, view.queue, view.planes};
        }
        view = {};
    }

    void clear(Group &group, Requeues &requeues) {
        for (size_t i = 0; i < ViewCount; ++i)
            clear(i, group.views[i], requeues);
        group.seq = 0;
    }

    void requeue(Requeues &requeues) {
        for (size_t i = 0; i < requeues.count; ++i) {
            auto &job = requeues.jobs[i];
            auto &camera = cameras[job.camera];
            // A stream reset cancels any QBUF detached before the reset.
            const std::lock_guard stream(camera.stream);
            const bool active =
                camera.device.load() == job.device && camera.generation == job.generation;
            const bool retiring =
                camera.retired.load() == job.device && camera.retired_generation == job.generation;
            if (!active && !retiring)
                continue;
            job.buffer.m.planes = job.planes.data();
            if (ioctl_next()(job.device, VIDIOC_QBUF, &job.buffer) < 0)
                dprintf(2, "Controller Utils camera: delayed QBUF failed: %s\n", strerror(errno));
        }
    }

    void reset_camera(size_t index, Requeues &requeues) {
        auto &camera = cameras[index];
        const int active = camera.device.load();
        ++camera.generation;
        camera.cadence.reset();
        for (auto &entry : camera.metadata)
            entry.reset();
        if (leased.views[index].device == active)
            leased.views[index].queue = {};
        for (auto &group : pending) {
            if (group.views[index].device == active)
                group.views[index].queue = {};
            clear(group, requeues);
        }
    }

    void reset_retired(size_t index) {
        auto &camera = cameras[index];
        const int old = camera.retired.exchange(-1);
        if (old < 0)
            return;
        ++camera.retired_generation;
        if (leased.views[index].device == old)
            leased.views[index].queue = {};
        for (auto &group : pending)
            if (group.views[index].device == old)
                group.views[index].queue = {};
    }

    bool control(std::string_view message, Requeues &requeues) {
        std::optional<bool> scene;
        bool release = false;
        if (message == "{\"scene\": 0}" || message == "{\"scene\": 1}") {
            scene = message[10] == '1';
        } else if (leased.seq) {
            char expected[48];
            const int count = snprintf(expected, sizeof(expected), "{\"release\": %llu",
                                       static_cast<unsigned long long>(leased.seq));
            const std::string_view prefix(expected, count);
            if (message.substr(0, prefix.size()) == prefix) {
                const auto suffix = message.substr(prefix.size());
                if (suffix == "}" || suffix == ", \"scene\": 0}" || suffix == ", \"scene\": 1}") {
                    release = true;
                    if (suffix.size() > 1)
                        scene = suffix[suffix.size() - 2] == '1';
                }
            }
        }
        if (!release && !scene.has_value()) {
            std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(),
                                                                               json_tokener_free);
            if (!parser)
                return false;
            json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT);
            Json fields(json_tokener_parse_ex(parser.get(), message.data(), message.size()),
                        json_object_put);
            if (!json_object_is_type(fields.get(), json_type_object) ||
                message.substr(json_tokener_get_parse_end(parser.get()))
                        .find_first_not_of(" \t\r\n") != std::string_view::npos)
                return false;
            json_object *value;
            if (json_object_object_get_ex(fields.get(), "release", &value)) {
                if (!leased.seq || !json_object_is_type(value, json_type_int) ||
                    json_object_get_uint64(value) != leased.seq)
                    return false;
                release = true;
            }
            if (json_object_object_get_ex(fields.get(), "scene", &value)) {
                if (!json_object_is_type(value, json_type_int) ||
                    json_object_get_int64(value) < 0 || json_object_get_int64(value) > 1)
                    return false;
                scene = json_object_get_int(value) != 0;
            }
            if ((!release && !scene.has_value()) ||
                json_object_object_length(fields.get()) != release + scene.has_value())
                return false;
        }
        if (release)
            clear(leased, requeues);
        cache_enabled |= scene.has_value();
        if (std::exchange(want_scene, scene.value_or(want_scene)) && !want_scene)
            clear(pending[false], requeues);
        return true;
    }

    void service_reader(Requeues &requeues) {
        const bool connected = bool(reader);
        if (connected) {
            char data[64];
            const ssize_t size = recv(reader.get(), data, sizeof(data), MSG_DONTWAIT | MSG_TRUNC);
            if (size > 0 ? (size > static_cast<ssize_t>(sizeof(data)) ||
                            !control(std::string_view(data, size), requeues))
                         : (!size || (errno != EAGAIN && errno != EINTR)))
                reader.reset();
        }
        if (leased.seq) {
            pollfd state{pidfd.get(), POLLIN, 0};
            if (poll(&state, 1, 0) > 0 && state.revents & POLLIN) {
                reader.reset();
                clear(leased, requeues);
            }
        }
        if (reader)
            return;
        if (connected) {
            registered = {};
            for (auto &group : pending)
                clear(group, requeues);
        }
        if (leased.seq)
            return;
        const double now = clock_seconds(CLOCK_MONOTONIC_COARSE);
        if (now < next_accept)
            return;
        next_accept = now + .050;
        pidfd.reset();
        FileDescriptor client(
            accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        ucred peer{};
        socklen_t cred_size = sizeof(peer);
        if (!client || getsockopt(client.get(), SOL_SOCKET, SO_PEERCRED, &peer, &cred_size) ||
            peer.uid != geteuid())
            return;
        int process = -1;
        socklen_t pid_size = sizeof(process);
        if (getsockopt(client.get(), SOL_SOCKET, SO_PEERPIDFD, &process, &pid_size) < 0)
            return;
        FileDescriptor process_fd(process);
        if (send(client.get(), calibration.data(), calibration.size(), MSG_NOSIGNAL) !=
            static_cast<ssize_t>(calibration.size()))
            return;
        reader = std::move(client);
        pidfd = std::move(process_fd);
        last_published = {};
        for (auto &camera : cameras)
            camera.cadence.reset();
        want_scene = true;
        cache_enabled = false;
    }

    void publish(bool ir, unsigned required, Requeues &requeues) {
        if (leased.seq)
            return;
        auto &group = pending[ir];
        std::array<double, ViewCount> sof{};
        for (size_t i = 0; i < ViewCount; ++i)
            sof[i] = group.views[i].sof;
        const auto selected = synchronized_views(sof, required);
        if (!selected)
            return;
        std::array<int, ViewCount> descriptors{};
        size_t count = 0;
        const uint64_t seq = sequence + 1;
        const double time = (group.views[0].time + group.views[1].time) / FrontViews;
        char header[1024];
        size_t used = 0;
        const auto append = [&](const char *format, auto... args) {
            const int written = snprintf(header + used, sizeof(header) - used, format, args...);
            if (written < 0 || static_cast<size_t>(written) >= sizeof(header) - used)
                return false;
            used += static_cast<size_t>(written);
            return true;
        };
        bool valid = append("{\"seq\":%llu,\"time\":%.6f,\"exposure\":\"%s\","
                            "\"storage\":\"udmabuf\",%s\"views\":[",
                            static_cast<unsigned long long>(seq), time, ir ? "ir" : "scene",
                            cache_enabled ? "" : "\"scene_control\":1,");
        std::array<std::pair<Registration *, Registration>, ViewCount> changes;
        size_t changed = 0;
        bool first = true;
        for (size_t i = 0; i < ViewCount && valid; ++i) {
            if (!(selected & (1U << i)))
                continue;
            const auto &view = group.views[i];
            const char *separator = std::exchange(first, false) ? "" : ",";
            const auto offset = static_cast<unsigned long long>(view.key.offset);
            const auto *serial = cameras[i].serial.c_str();
            if (!cache_enabled) {
                descriptors[count++] = view.file->get();
                valid = append("%s[\"%s\",%u,%llu]", separator, serial, view.stride, offset);
                continue;
            }
            auto *slot = &registered.front();
            for (auto &entry : registered) {
                if (entry.id && entry.key == view.key) {
                    slot = &entry;
                    break;
                }
                if (entry.used < slot->used)
                    slot = &entry;
            }
            changes[changed++] = {slot, *slot};
            const uint64_t stamp = seq * ViewCount + i;
            int fd_index = -1;
            if (!slot->id || !(slot->key == view.key)) {
                *slot = {view.key, stamp, stamp};
                fd_index = static_cast<int>(count);
                descriptors[count++] = view.file->get();
            }
            slot->used = stamp;
            valid = append("%s[\"%s\",%u,%llu,%llu,%d]", separator, serial, view.stride, offset,
                           static_cast<unsigned long long>(slot->id), fd_index);
        }
        valid = valid && append("%s", "]}");
        alignas(cmsghdr) char control[CMSG_SPACE(ViewCount * sizeof(int))]{};
        iovec body{header, used};
        msghdr packet{};
        packet.msg_iov = &body;
        packet.msg_iovlen = 1;
        if (count) {
            packet.msg_control = control;
            packet.msg_controllen = CMSG_SPACE(count * sizeof(int));
            auto *rights = CMSG_FIRSTHDR(&packet);
            rights->cmsg_level = SOL_SOCKET;
            rights->cmsg_type = SCM_RIGHTS;
            rights->cmsg_len = CMSG_LEN(count * sizeof(int));
            memcpy(CMSG_DATA(rights), descriptors.data(), count * sizeof(int));
        }
        if (valid && sendmsg(reader.get(), &packet, MSG_NOSIGNAL) == static_cast<ssize_t>(used)) {
            sequence = leased.seq = seq;
            last_published[ir] = std::max(sof[0], sof[1]);
            for (size_t i = 0; i < ViewCount; ++i)
                if (selected & (1U << i))
                    leased.views[i] = std::exchange(group.views[i], View{});
        } else {
            while (changed) {
                const auto &[slot, original] = changes[--changed];
                *slot = original;
            }
            clear(group, requeues);
        }
    }

    void dequeue(size_t index, const v4l2_buffer &buffer, Requeues &requeues) {
        auto &camera = cameras[index];
        if (buffer.memory != V4L2_MEMORY_DMABUF || buffer.length != 2 ||
            (buffer.flags & (V4L2_BUF_FLAG_TIMESTAMP_MASK | V4L2_BUF_FLAG_ERROR)) !=
                V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC)
            return;
        service_reader(requeues);
        if (!reader)
            return;
        const double sof = sof_time(camera, buffer.m.planes[1]);
        if (!sof)
            return;
        const auto exposure = camera.cadence.classify(sof);
        const bool front = index < FrontViews;
        if (exposure == Exposure::Ignore ||
            (exposure == Exposure::Scene && (!want_scene || !front)))
            return;
        const bool ir = exposure == Exposure::Ir;
        auto &view = pending[ir].views[index];
        if (sof <= std::max(last_published[ir], view.sof) + Tolerance)
            return;
        const double time = capture_time(buffer, sof);
        if (!time)
            return;
        const auto &pixels = buffer.m.planes[0];
        const auto source = backing.find(pixels.m.fd);
        struct stat dma{};
        if (source == backing.end() || pixels.data_offset ||
            pixels.bytesused < camera.stride * camera.height || fstat(pixels.m.fd, &dma) < 0 ||
            !source->second.dma.matches(dma))
            return;
        FileDescriptor lease(fcntl(pixels.m.fd, F_DUPFD_CLOEXEC, 3));
        if (!lease || !sync_read(lease.get(), DMA_BUF_SYNC_START))
            return;
        if (view.file) {
            // Share a synchronized IR group before any of its views is replaced.
            if (ir)
                publish(true, 1U << index, requeues);
            clear(index, view, requeues);
        }
        view = {
            source->second.file,
            std::move(lease),
            Identity::of(dma),
            {source->second.source, source->second.offset, size_t(camera.stride) * camera.height},
            camera.stride,
            sof,
            time - (ir ? 0 : .00836),
            camera.device.load()};
        publish(ir, ir ? AllMask : FrontMask, requeues);
    }

  public:
    explicit CameraHook(const char *config) {
        std::ifstream input(config);
        std::string packet;
        if (!std::getline(input, packet) || packet.empty() || packet.size() > 131072)
            return;
        Json parsed(json_tokener_parse(packet.c_str()), json_object_put);
        json_object *version, *metadata, *entries;
        if (!parsed || !json_object_object_get_ex(parsed.get(), "version", &version) ||
            json_object_get_int(version) != 1 ||
            !json_object_object_get_ex(parsed.get(), "metadata", &metadata) ||
            !json_object_object_get_ex(metadata, "cameras", &entries))
            return;
        for (auto &camera : cameras) {
            json_object *entry, *serial;
            if (!json_object_object_get_ex(entries, camera.name, &entry) ||
                !json_object_object_get_ex(entry, "serialNumber", &serial) ||
                !json_object_is_type(serial, json_type_string))
                return;
            camera.serial = json_object_get_string(serial);
            if (camera.serial.empty() || camera.serial.size() > 64 ||
                camera.serial.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") !=
                    std::string::npos)
                return;
        }
        const auto uid = geteuid();
        const char *runtime = getenv("XDG_RUNTIME_DIR");
        std::string directory = runtime ? runtime : "/run/user/" + std::to_string(uid);
        struct stat info{};
        if (stat(directory.c_str(), &info) < 0 || !S_ISDIR(info.st_mode) || info.st_uid != uid ||
            (info.st_mode & 077))
            return;
        path = directory + "/controller-utils-camera.sock";
        sockaddr_un address{};
        if (path.size() >= sizeof(address.sun_path))
            return;
        address.sun_family = AF_UNIX;
        memcpy(address.sun_path, path.c_str(), path.size() + 1);
        lock.reset(open((path + ".lock").c_str(), O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_RDWR, 0600));
        if (!lock || flock(lock.get(), LOCK_EX | LOCK_NB) < 0)
            return;
        if (lstat(path.c_str(), &info) == 0) {
            if (!S_ISSOCK(info.st_mode) || info.st_uid != uid)
                return;
            FileDescriptor probe(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
            if (!probe ||
                connect(probe.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)) ==
                    0 ||
                errno != ECONNREFUSED)
                return;
            if (unlink(path.c_str()) < 0)
                return;
        }
        listener.reset(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (!listener ||
            bind(listener.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0 ||
            chmod(path.c_str(), 0600) < 0 || listen(listener.get(), 2) < 0) {
            listener.reset();
            return;
        }
        calibration = std::move(packet);
        dprintf(2, "Controller Utils camera: sharing enabled\n");
    }

    void created(int fd, const udmabuf_create &request) {
        if (!listener || std::none_of(cameras.begin(), cameras.end(), [&](const auto &camera) {
                return request.size == camera.dma_size;
            }))
            return;
        char path[64];
        snprintf(path, sizeof(path), "/proc/self/fd/%u", request.memfd);
        FileDescriptor source(open(path, O_RDONLY | O_CLOEXEC));
        struct stat file{}, dma{};
        if (!source || fstat(source.get(), &file) < 0 || fstat(fd, &dma) < 0 ||
            !S_ISREG(file.st_mode) || file.st_size < 0 ||
            request.offset > static_cast<uint64_t>(file.st_size) ||
            request.size > static_cast<uint64_t>(file.st_size) - request.offset)
            return;
        const int seals = fcntl(source.get(), F_GET_SEALS);
        if (seals < 0 || !(seals & F_SEAL_SHRINK))
            return;
        std::lock_guard guard(mutex);
        for (auto entry = backing.begin(); entry != backing.end();) {
            struct stat current{};
            if (fstat(entry->first, &current) < 0 || !entry->second.dma.matches(current))
                entry = backing.erase(entry);
            else
                ++entry;
        }
        if (backing.size() < 256)
            backing.insert_or_assign(
                fd, Backing{std::make_shared<FileDescriptor>(std::move(source)), Identity::of(dma),
                            Identity::of(file), request.offset});
    }

    int close_fd(int fd) {
        const int previous = errno;
        const auto close = close_next();
        if (!listener || fd < 0)
            return close(fd);
        Requeues requeues;
        if (camera_fd(fd)) {
            const auto streams = lock_streams();
            const std::lock_guard guard(mutex);
            for (size_t i = 0; i < ViewCount; ++i) {
                if (cameras[i].device.load() == fd) {
                    reset_camera(i, requeues);
                    cameras[i].device.store(-1);
                }
                if (cameras[i].retired.load() == fd)
                    reset_retired(i);
            }
        }
        const auto same_fd = [fd](const auto &entry) {
            return entry.fd.load(std::memory_order_relaxed) == fd;
        };
        const bool metadata_fd = std::any_of(cameras.begin(), cameras.end(), [&](const auto &c) {
            return std::any_of(c.metadata.begin(), c.metadata.end(), same_fd);
        });
        int result, error;
        {
            std::unique_lock lock(mutex, std::defer_lock);
            if (metadata_fd) {
                lock.lock();
                for (auto &camera : cameras)
                    for (auto &entry : camera.metadata)
                        if (same_fd(entry))
                            entry.reset();
            } else {
                requeue(requeues);
            }
            errno = previous;
            result = close(fd);
            error = errno;
        }
        if (metadata_fd)
            requeue(requeues);
        errno = error;
        return result;
    }

    int configure(int fd, unsigned long request, void *arg) {
        const auto next = ioctl_next();
        const int previous = errno;
        struct stat dev{};
        std::string name;
        if (!fstat(fd, &dev) && S_ISCHR(dev.st_mode) && major(dev.st_rdev) == 81) {
            std::ifstream input("/sys/dev/char/81:" + std::to_string(minor(dev.st_rdev)) + "/name");
            std::getline(input, name);
        }
        std::array<uint32_t, ViewCount> formats{};
        for (size_t i = 0; i < ViewCount; ++i)
            formats[i] = cameras[i].route.format(name);
        errno = previous;
        if (std::none_of(formats.begin(), formats.end(), [](auto format) { return format != 0; }))
            return next(fd, request, arg);
        if (request != VIDIOC_REQBUFS) {
            const int result = next(fd, request, arg);
            const int error = errno;
            if (!result &&
                std::find(formats.begin(), formats.end(), V4L2_PIX_FMT_NV12) != formats.end()) {
                const std::lock_guard guard(mutex);
                for (size_t i = 0; i < ViewCount; ++i) {
                    if (formats[i] != V4L2_PIX_FMT_NV12)
                        continue;
                    if (request == SetPlaneLayout)
                        cameras[i].isp_luma = static_cast<CamssPlaneLayout *>(arg)->linear_luma();
                    else if (static_cast<v4l2_format *>(arg)->type == Capture)
                        cameras[i].isp_luma.reset();
                }
            }
            errno = error;
            return result;
        }

        Requeues requeues;
        int result, error;
        {
            const auto streams = lock_streams();
            result = next(fd, request, arg);
            error = errno;
            const auto &buffers = *static_cast<v4l2_requestbuffers *>(arg);
            if (!result && buffers.type == Capture) {
                v4l2_format format{};
                format.type = Capture;
                const auto &pixels = format.fmt.pix_mp;
                const bool valid = buffers.count >= MinBuffers &&
                                   buffers.memory == V4L2_MEMORY_DMABUF &&
                                   !next(fd, VIDIOC_G_FMT, &format) && pixels.num_planes == 2;
                const std::lock_guard guard(mutex);
                for (size_t i = 0; i < ViewCount; ++i) {
                    auto &camera = cameras[i];
                    if (camera.device.load() == fd) {
                        reset_camera(i, requeues);
                        camera.device.store(-1);
                    }
                    if (camera.retired.load() == fd)
                        reset_retired(i);
                    if (!valid || !formats[i] || pixels.width != camera.width ||
                        pixels.height != camera.height || pixels.pixelformat != formats[i])
                        continue;
                    const auto &first = pixels.plane_fmt[0];
                    const LumaPlane reported{first.bytesperline, first.sizeimage};
                    const auto plane = formats[i] == V4L2_PIX_FMT_NV12
                                           ? camera.isp_luma.value_or(reported)
                                           : reported;
                    if (!plane.fits(camera.width, camera.height,
                                    std::min<size_t>(first.sizeimage, camera.dma_size)))
                        continue;
                    if (const int old = camera.device.load(); old >= 0) {
                        reset_retired(i);
                        camera.retired_generation = camera.generation;
                        camera.retired.store(old);
                        ++camera.generation;
                        camera.cadence.reset();
                        for (auto &entry : camera.metadata)
                            entry.reset();
                        for (auto &group : pending)
                            clear(group, requeues);
                    }
                    camera.stride = plane.stride;
                    camera.device.store(fd);
                }
            }
        }
        requeue(requeues);
        errno = error;
        return result;
    }

    int camera_ioctl(int fd, unsigned long request, void *arg) {
        const auto next = ioctl_next();
        if (!listener || !arg)
            return next(fd, request, arg);
        if (request == VIDIOC_S_FMT || request == SetPlaneLayout || request == VIDIOC_REQBUFS)
            return configure(fd, request, arg);
        auto camera = std::find_if(cameras.begin(), cameras.end(),
                                   [fd](const auto &item) { return item.device.load() == fd; });
        if (fd >= 0 && camera == cameras.end())
            camera = std::find_if(cameras.begin(), cameras.end(),
                                  [fd](const auto &item) { return item.retired.load() == fd; });
        if (fd < 0 || camera == cameras.end())
            return next(fd, request, arg);

        const auto index = static_cast<size_t>(camera - cameras.begin());
        Requeues requeues;
        if (request == VIDIOC_DQBUF || request == VIDIOC_STREAMOFF) {
            int result, error;
            {
                std::unique_lock stream(camera->stream, std::defer_lock);
                if (request == VIDIOC_STREAMOFF)
                    stream.lock();
                result = next(fd, request, arg);
                error = errno;
                const auto *buffer =
                    request == VIDIOC_DQBUF ? static_cast<v4l2_buffer *>(arg) : nullptr;
                if (!result && (!buffer || (buffer->type == Capture && buffer->m.planes))) {
                    const std::lock_guard guard(mutex);
                    if (buffer) {
                        if (camera->device.load() == fd)
                            dequeue(index, *buffer, requeues);
                    } else if (camera->device.load() == fd) {
                        reset_camera(index, requeues);
                    } else if (camera->retired.load() == fd) {
                        reset_retired(index);
                    }
                }
            }
            requeue(requeues);
            errno = error;
            return result;
        }
        const int previous = errno;
        auto &buffer = *static_cast<v4l2_buffer *>(arg);
        bool held = false;
        if (buffer.type == Capture && buffer.memory == V4L2_MEMORY_DMABUF && buffer.length == 2 &&
            buffer.m.planes) {
            const std::lock_guard guard(mutex);
            if (camera->device.load() == fd || camera->retired.load() == fd) {
                service_reader(requeues);
                const std::array<View *, 3> views = {&leased.views[index], &pending[0].views[index],
                                                     &pending[1].views[index]};
                struct stat dma{};
                if (std::any_of(views.begin(), views.end(),
                                [](auto *view) { return bool(view->file); }) &&
                    !fstat(buffer.m.planes[0].m.fd, &dma)) {
                    for (auto *view : views) {
                        if (view->file && view->identity.matches(dma)) {
                            // The remaining buffers continue streaming even if the reader is
                            // suspended.
                            view->device = fd;
                            view->queue = buffer;
                            std::copy_n(buffer.m.planes, 2, view->planes.begin());
                            held = true;
                            break;
                        }
                    }
                }
            }
        }
        requeue(requeues);
        errno = previous;
        return held ? 0 : next(fd, request, arg);
    }
};

CameraHook *camera_hook() {
    // XRService threads may still be using the hooks during static teardown.
    static auto *hook = []() -> CameraHook * {
        const char *config = getenv("CONTROLLER_UTILS_CAMERA_CALIBRATION");
        char executable[1024]{};
        if (!config || readlink("/proc/self/exe", executable, sizeof(executable) - 1) <= 0)
            return nullptr;
        const char *name = strrchr(executable, '/');
        if (!name || strcmp(name, "/XRService"))
            return nullptr;
        auto *instance = new CameraHook(config);
        active_hook.store(instance);
        return instance;
    }();
    return hook;
}
} // namespace

extern "C" __attribute__((visibility("default"))) int close(int fd) {
    if (!inside_hook) {
        if (auto *hook = active_hook.load()) {
            const HookCall call;
            return hook->close_fd(fd);
        }
    }
    return close_next()(fd);
}

extern "C" __attribute__((visibility("default"))) int ioctl(int fd, unsigned long request, ...) {
    va_list arguments;
    va_start(arguments, request);
    const auto arg = va_arg(arguments, uintptr_t);
    va_end(arguments);
    const int previous = errno;
    if (!inside_hook &&
        (request == VIDIOC_S_FMT || request == SetPlaneLayout || request == VIDIOC_REQBUFS ||
         request == VIDIOC_DQBUF || request == VIDIOC_QBUF || request == VIDIOC_STREAMOFF)) {
        const HookCall call;
        if (auto *hook = camera_hook()) {
            errno = previous;
            return hook->camera_ioctl(fd, request, reinterpret_cast<void *>(arg));
        }
    }
    errno = previous;
    auto next = ioctl_next();
    const int result = next(fd, request, arg);
    const int error = errno;
    if (!inside_hook && result >= 0 && request == UDMABUF_CREATE && arg) {
        const HookCall call;
        if (auto *hook = camera_hook())
            hook->created(result, *reinterpret_cast<const udmabuf_create *>(arg));
    }
    errno = error;
    return result;
}
