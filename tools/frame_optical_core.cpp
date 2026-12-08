#include "frame_optical_core.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <mutex>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace ct::frame {
namespace {
using namespace json;
constexpr double HalfPi = 1.5707963267948966;
constexpr int Isolation = 65;
const auto PageSize = uint64_t(getpagesize());
constexpr std::array Names{"slam_left", "slam_right", "upper_left", "upper_right"};

void require(bool valid, const char *message) {
    if (!valid)
        throw std::invalid_argument(message);
}
Vector3 unit(Vector3 vector) {
    const double length = norm(vector);
    require(std::isfinite(length) && length >= 1e-6, "Undefined direction");
    return scale(vector, 1 / length);
}
bool orthonormal(const Basis &axes) {
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j <= i; ++j)
            if (!(std::abs(dot(axes[i], axes[j]) - (i == j)) <= 1e-4 + (i == j ? 1e-5 : 0)))
                return false;
    return true;
}
Basis axes(json_object *object) {
    auto x = numbers<3>(field(object, "plus_x")), z = numbers<3>(field(object, "plus_z"));
    return {x, cross(z, x), z};
}
uint64_t unsigned_integer(json_object *value) {
    require(integer(value) >= 0, "Expected unsigned integer");
    return json_object_get_uint64(value);
}
template <class T> T distorted(T angle, const std::array<double, 4> &k) {
    const T t = angle * angle;
    return angle * (1 + t * (T(k[0]) + t * (T(k[1]) + t * (T(k[2]) + t * T(k[3])))));
}
template <class T> std::array<T, 2> project(const Camera &camera, const std::array<T, 3> &point) {
    std::array<T, 3> ray{};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            ray[i] += (point[j] - T(camera.origin[j])) * T(camera.axes[i][j]);
    const T radius = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1]);
    const T factor =
        distorted(std::atan2(radius, ray[2]), camera.distortion) / std::max(radius, T(1e-12));
    return {ray[0] * factor * T(camera.focal[0]) + T(camera.center[0]),
            ray[1] * factor * T(camera.focal[1]) + T(camera.center[1])};
}
} // namespace

Vector3 local(const Basis &axes, const Vector3 &point) {
    return {dot(axes[0], point), dot(axes[1], point), dot(axes[2], point)};
}
Vector3 world(const Basis &axes, const Vector3 &point) {
    return add(add(scale(axes[0], point[0]), scale(axes[1], point[1])), scale(axes[2], point[2]));
}
Pixel Camera::project(const Vector3 &point) const {
    return frame::project(*this, point);
}
std::optional<Vector3> Camera::direction(const Pixel &pixel) const {
    const double x = (pixel[0] - center[0]) / focal[0], y = (pixel[1] - center[1]) / focal[1];
    const double radius = std::hypot(x, y),
                 target = std::min(radius, distorted(HalfPi, distortion));
    const auto [a, b, c, d] = distortion;
    double angle = std::min(radius, HalfPi), step = 0;
    for (int i = 0; i < 5; ++i) {
        const double t = angle * angle;
        const double slope = 1 + t * (3 * a + t * (5 * b + t * (7 * c + t * 9 * d)));
        step = (distorted(angle, distortion) - target) / std::max(slope, 1e-12);
        angle = std::clamp(angle - step, 0., HalfPi);
    }
    if (!(std::abs(step) <= 1e-9) || std::abs(angle - (HalfPi - 1e-6)) < 1e-7) {
        double low = 0, high = HalfPi;
        for (int i = 0; i < 24; ++i) {
            const double mid = (low + high) / 2;
            (distorted(mid, distortion) < radius ? low : high) = mid;
        }
        angle = (low + high) / 2;
    }
    if (!(angle < HalfPi - 1e-6) || !std::isfinite(radius))
        return {};
    const double factor = std::sin(angle) / std::max(radius, 1e-15);
    return world(axes, {x * factor, y * factor, std::cos(angle)});
}

Calibration calibration(json_object *packet, std::string_view headset) {
    auto *device = field(packet, "device");
    const auto serial = string(field(device, "device_serial_number"));
    require(integer(field(packet, "version")) == 1 && !serial.empty() &&
                (headset.empty() || serial == headset),
            "Raw camera feed does not match this Frame");
    auto *entries = field(field(packet, "rig"), "cameras");
    auto *metadata = field(field(packet, "metadata"), "cameras");
    Calibration result{};
    for (size_t n = 0; n < Names.size(); ++n) {
        json_object *config = nullptr;
        for (size_t i = 0; i < array_size(entries); ++i) {
            auto *entry = item(entries, i);
            if (string(field(entry, "sourceCamera")) == Names[n])
                config = entry;
        }
        auto &camera = result.cameras[n];
        auto *e = field(config, "extrinsics"), *k = field(config, "intrinsics");
        auto *parent = find(config, "parent"), *rotate = find(config, "preRotateClockwiseByDeg");
        require((!parent || (n >= 2 && string(parent) == (n == 2 ? "Cam1" : "Cam0"))) &&
                    (!rotate || number(rotate) == 0) &&
                    string(field(config, "cameraModel")) == "kb" &&
                    string(field(e, "__units")) == "mm",
                "Unsupported tracking camera calibration");
        camera.width = n < 2 ? 1056 : 640;
        camera.height = n < 2 ? 1024 : 480;
        require(integer(field(config, "width")) == camera.width &&
                    integer(field(config, "height")) == camera.height,
                "Invalid Frame camera dimensions");
        camera.serial = string(field(field(metadata, Names[n]), "serialNumber"));
        const auto first = result.cameras.begin();
        require(!camera.serial.empty() && std::none_of(first, first + n,
                                                       [&](const Camera &other) {
                                                           return other.serial == camera.serial;
                                                       }),
                "Missing or repeated camera serial");
        camera.origin = scale(numbers<3>(field(e, "position")), .001);
        camera.axes = axes(e);
        camera.focal = {number(field(k, "fx")), number(field(k, "fy"))};
        camera.center = {number(field(k, "cx")), number(field(k, "cy"))};
        for (size_t i = 0; i < camera.distortion.size(); ++i)
            camera.distortion[i] = number(field(k, (std::string("k") + char('1' + i)).c_str()));
        require(orthonormal(camera.axes) && camera.focal[0] > 0 && camera.focal[1] > 0,
                "Invalid camera calibration");
    }
    auto *cad = field(field(device, "cv"), "cad_from_cal"), *head = field(device, "head");
    const auto cad_axes = axes(cad), head_axes = axes(head);
    for (size_t i = 0; i < 3; ++i)
        result.head[i] = local(cad_axes, head_axes[i]);
    result.offset = local(head_axes, subtract(numbers<3>(field(cad, "position")),
                                              numbers<3>(field(head, "position"))));
    require(orthonormal(result.head) &&
                std::all_of(result.offset.begin(), result.offset.end(),
                            [](double offset) { return std::isfinite(offset); }),
            "Invalid headset calibration");
    return result;
}

struct CameraFeed::Mapping {
    uint64_t id = 0, offset = 0;
    Image image;
    int sync_fd = -1;
    Mapping() = default;
    Mapping(const Mapping &) = delete;
    Mapping &operator=(const Mapping &) = delete;
    ~Mapping() {
        finish();
    }
    static bool sync(int fd, uint64_t phase) {
        dma_buf_sync request{DMA_BUF_SYNC_READ | phase};
        int result;
        do {
            result = ioctl(fd, DMA_BUF_IOCTL_SYNC, &request);
        } while (result < 0 && (errno == EINTR || errno == EAGAIN));
        return result == 0;
    }
    bool finish() {
        if (image)
            munmap(const_cast<uint8_t *>(image.data), size_t(image.stride) * image.height);
        image = {};
        const int fd = std::exchange(sync_fd, -1);
        return fd < 0 || sync(fd, DMA_BUF_SYNC_END);
    }

    void map(int fd, const Camera &camera, int stride, uint64_t start, bool shared) {
        const size_t size = size_t(stride) * camera.height;
        struct stat info{};
        require(fstat(fd, &info) == 0 && info.st_size >= 0 && start <= uint64_t(info.st_size) &&
                    size <= uint64_t(info.st_size) - start,
                "Raw camera buffer is too short");
        if (shared) {
            const int flags = fcntl(fd, F_GETFL), seals = fcntl(fd, F_GET_SEALS);
            require(flags >= 0 && (flags & O_ACCMODE) == O_RDONLY && seals >= 0 &&
                        (seals & F_SEAL_SHRINK),
                    "Invalid read-only camera backing");
        } else {
            if (sync(fd, DMA_BUF_SYNC_START))
                sync_fd = fd;
            else {
                const int seals = errno == ENOTTY ? fcntl(fd, F_GET_SEALS) : -1;
                constexpr int required = F_SEAL_WRITE | F_SEAL_SHRINK;
                require(seals >= 0 && (seals & required) == required, "Unsealed camera memory");
            }
        }
        void *bytes = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, start);
        if (bytes == MAP_FAILED)
            throw std::system_error(errno, std::generic_category(), "Mapping camera buffer");
        image = {static_cast<const uint8_t *>(bytes), camera.width, camera.height, stride};
        offset = start;
    }
};

CameraFeed::CameraFeed(FileDescriptor socket) : socket_(std::move(socket)) {
    ucred peer{};
    socklen_t size = sizeof(peer);
    require(getsockopt(fd(), SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == getuid(),
            "Camera provider belongs to a different user");
}
CameraFeed::~CameraFeed() = default;

json::Value CameraFeed::receive(std::array<FileDescriptor, 4> &fds) {
    char body[131072];
    alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))];
    iovec data{body, sizeof(body)};
    msghdr packet{};
    packet.msg_iov = &data;
    packet.msg_iovlen = 1;
    packet.msg_control = control;
    packet.msg_controllen = sizeof(control);
    ssize_t size;
    do {
        size = recvmsg(fd(), &packet, MSG_CMSG_CLOEXEC);
    } while (size < 0 && errno == EINTR);
    if (size < 0) {
        if (errno == EAGAIN || errno == ECONNRESET || errno == ENOTCONN)
            return {};
        throw std::system_error(errno, std::generic_category(), "Receiving camera packet");
    }
    size_t count = 0;
    for (auto *c = CMSG_FIRSTHDR(&packet); c; c = CMSG_NXTHDR(&packet, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            continue;
        for (size_t i = 0; i + sizeof(int) <= c->cmsg_len - CMSG_LEN(0); i += sizeof(int)) {
            int fd;
            std::memcpy(&fd, CMSG_DATA(c) + i, sizeof(fd));
            if (count < fds.size())
                fds[count].reset(fd);
            else
                close(fd);
            ++count;
        }
    }
    require(!(packet.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) && count <= fds.size(),
            "Raw camera packet too large");
    return size ? parse(parser_.get(), {body, size_t(size)}, sizeof(body)) : json::Value{};
}
bool CameraFeed::send(std::string_view message) {
    ssize_t sent;
    do {
        sent = ::send(fd(), message.data(), message.size(), MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent == ssize_t(message.size());
}
std::optional<Calibration> CameraFeed::handshake(std::string_view headset) {
    std::array<FileDescriptor, 4> fds;
    auto packet = receive(fds);
    require(!fds[0], "Unexpected camera descriptors in calibration");
    if (!packet)
        return {};
    auto *control = find(packet.get(), "scene_control");
    scene_control_ = control && integer(control) == 1;
    return calibration(packet.get(), headset);
}
bool CameraFeed::scene(bool want) {
    if (!scene_control_ || scene_ == want)
        return true;
    scene_ = want;
    return send(want ? "{\"scene\": 1}" : "{\"scene\": 0}");
}
bool CameraFeed::frame(const Cameras &cameras,
                       const std::function<void(bool, double, const Images &)> &use, bool want) {
    std::array<FileDescriptor, 4> fds;
    auto packet = receive(fds);
    if (!packet)
        return false;
    auto *p = packet.get(), *views = field(p, "views"), *storage = find(p, "storage");
    const bool shared = storage && string(storage) == "udmabuf";
    const auto seq = unsigned_integer(field(p, "seq"));
    const auto time = number(field(p, "time"));
    const auto exposure = string(field(p, "exposure"));
    const size_t count = array_size(views);
    require((!seen_ || seq > previous_) && time > 0 && count && count <= cameras.size() &&
                (!storage || shared) && (exposure == "ir" || exposure == "scene"),
            "Invalid raw camera group");
    {
        std::array<Mapping, 4> transient;
        std::list<Mapping> evicted;
        Images images{};
        unsigned used = 0;
        for (size_t i = 0; i < count; ++i) {
            auto *view = item(views, i);
            const size_t fields = array_size(view);
            const bool registered = shared && fields == 5;
            require(registered || fields == (shared ? 3U : 2U), "Invalid raw camera view");
            const auto serial = string(item(view, 0));
            const auto camera = std::find_if(cameras.begin(), cameras.end(),
                                             [&](const Camera &c) { return serial == c.serial; });
            require(camera != cameras.end() && !images[camera - cameras.begin()],
                    "Unknown or repeated raw camera");
            const auto stride = integer(item(view, 1));
            const auto offset = shared ? unsigned_integer(item(view, 2)) : 0;
            const auto id = registered ? unsigned_integer(item(view, 3)) : 0;
            const auto index = registered ? integer(item(view, 4)) : int64_t(i);
            require(camera->width <= stride && stride <= 8192 && offset % PageSize == 0 &&
                        (!registered || id),
                    "Invalid raw camera dimensions or registration");
            require((registered && index == -1) || (index >= 0 && index < int64_t(fds.size()) &&
                                                    fds[index] && !(used & (1U << index))),
                    "Invalid raw camera descriptor index");
            if (index >= 0)
                used |= 1U << index;
            auto &image = images[camera - cameras.begin()];
            if (!registered) {
                transient[i].map(fds[index].get(), *camera, stride, offset, shared);
                image = transient[i].image;
                continue;
            }
            auto entry = std::find_if(cache_.begin(), cache_.end(),
                                      [id](const Mapping &mapping) { return mapping.id == id; });
            if (index < 0) {
                require(entry != cache_.end() && entry->offset == offset &&
                            entry->image.width == camera->width &&
                            entry->image.height == camera->height && entry->image.stride == stride,
                        "Unknown camera buffer or changed layout");
                cache_.splice(cache_.end(), cache_, entry);
            } else {
                require(entry == cache_.end(), "Repeated raw camera buffer registration");
                auto &mapping = cache_.emplace_back();
                mapping.map(fds[index].get(), *camera, stride, offset, true);
                mapping.id = id;
            }
            image = cache_.back().image;
            if (cache_.size() > 64)
                evicted.splice(evicted.end(), cache_, cache_.begin());
        }
        for (size_t i = 0; i < fds.size(); ++i)
            require(bool(fds[i]) == bool(used & (1U << i)), "Unexpected raw camera descriptors");
        use(exposure == "ir", time, images);
        for (auto &mapping : transient)
            if (!mapping.finish())
                throw std::system_error(errno, std::generic_category(), "Ending camera DMA read");
    }
    for (auto &fd : fds)
        fd.reset();
    previous_ = seq;
    seen_ = true;
    auto *control = find(p, "scene_control");
    scene_control_ |= control && integer(control) == 1;
    auto release = "{\"release\": " + std::to_string(seq);
    if (scene_control_) {
        scene_ = want;
        release += scene_ ? ", \"scene\": 1" : ", \"scene\": 0";
    }
    return send(release + "}");
}

namespace {
double dist2(Pixel a, Pixel b) {
    const double x = a[0] - b[0], y = a[1] - b[1];
    return x * x + y * y;
}
bool close_to(Pixel point, const Pixel *first, const Pixel *end, double radius, bool inclusive) {
    return std::any_of(first, end, [&](Pixel other) {
        const double d = dist2(point, other);
        return inclusive ? d <= radius * radius : d < radius * radius;
    });
}
template <size_t N>
bool close_to(Pixel point, const Points<N> &points, double radius, bool inclusive = false) {
    return close_to(point, points.begin(), points.end(), radius, inclusive);
}
Crop whole(Image image) {
    return {0, 0, image.width, image.height};
}
struct Midpoint {
    Vector3 point;
    double left, right, gap;
};
Midpoint midpoint(Vector3 a, Vector3 u, Vector3 b, Vector3 v) {
    const auto delta = subtract(a, b);
    const double uv = dot(u, v), du = dot(u, delta), dv = dot(v, delta);
    const double divisor = 1 - uv * uv;
    const double s = (uv * dv - du) / divisor, t = (dv - uv * du) / divisor;
    const auto p = add(a, scale(u, s)), q = add(b, scale(v, t));
    return {scale(add(p, q), .5), s, t, distance(p, q)};
}

std::optional<Vector3> solve(const Basis &a, const Vector3 &b) {
    const double mean = (a[0][0] + a[1][1] + a[2][2]) / 3;
    Basis centered = a;
    double squares = 0;
    for (size_t i = 0; i < 3; ++i) {
        centered[i][i] -= mean;
        squares += dot(centered[i], centered[i]);
    }
    const double spread = std::sqrt(squares / 6);
    if (spread > 0) {
        // Eigenvalues of the symmetric normal matrix give the 2-norm condition number.
        const double det = dot(centered[0], cross(centered[1], centered[2]));
        const double angle =
            std::acos(std::clamp(det / (2 * spread * spread * spread), -1., 1.)) / 3;
        const double high = mean + 2 * spread * std::cos(angle);
        const double low = mean + 2 * spread * std::cos(angle + 4 * HalfPi / 3);
        if (low <= 0 || high > 1600 * low)
            return {};
    }
    const auto x = cross(a[1], a[2]), y = cross(a[2], a[0]), z = cross(a[0], a[1]);
    return scale(add(add(scale(x, b[0]), scale(y, b[1])), scale(z, b[2])), 1 / dot(a[0], x));
}
} // namespace

Centers centroids(Image image, Crop crop, int threshold, int max_area) {
    std::array<int, 4096> pixels;
    int count = 0;
    for (int y = crop.top; y < crop.bottom; ++y) {
        const auto *row = image.row(y);
        const auto collect = [&](int first, int end) {
            for (int x = first; x < end; ++x)
                if (row[x] >= threshold) {
                    if (count == int(pixels.size()))
                        return false;
                    pixels[count++] = y * image.width + x;
                }
            return true;
        };
        int x = crop.left;
#if defined(__ARM_NEON) && defined(__aarch64__)
        const auto cutoff = vdupq_n_u8(threshold);
        for (; x + 16 <= crop.right; x += 16)
            if (vmaxvq_u8(vcgeq_u8(vld1q_u8(row + x), cutoff)) && !collect(x, x + 16))
                return {};
#else
        if (threshold >= 128) {
            constexpr uint64_t High = 0x8080808080808080ULL;
            const uint64_t bias = (256 - threshold) * 0x0101010101010101ULL;
            for (; x + 8 <= crop.right; x += 8) {
                uint64_t word;
                std::memcpy(&word, row + x, sizeof(word));
                if ((((word & ~High) + bias) & word & High) && !collect(x, x + 8))
                    return {};
            }
        }
#endif
        if (!collect(x, crop.right))
            return {};
    }

    Centers centers;
    std::array<bool, 4096> seen;
    std::fill_n(seen.begin(), count, false);
    std::array<int, 4096> queue;
    for (int i = 0; i < count; ++i) {
        if (seen[i])
            continue;
        seen[i] = true;
        queue[0] = pixels[i];
        int area = 1, weighted_x = 0, weighted_y = 0, weight = 0;
        for (int n = 0; n < area; ++n) {
            const int pos = queue[n], x = pos % image.width, y = pos / image.width;
            if (area <= max_area) {
                const int w = image.row(y)[x];
                weight += w;
                weighted_x += x * w;
                weighted_y += y * w;
            }
            for (int dy = -1; dy <= 1; ++dy) {
                const int row = y + dy;
                if (row < crop.top || row >= crop.bottom)
                    continue;
                const int low = row * image.width + std::max(x - 1, crop.left);
                const int high = row * image.width + std::min(x + 1, crop.right - 1);
                for (auto *p = std::lower_bound(pixels.data(), pixels.data() + count, low);
                     p != pixels.data() + count && *p <= high; ++p) {
                    const auto index = p - pixels.data();
                    if (!seen[index]) {
                        seen[index] = true;
                        queue[area++] = *p;
                    }
                }
            }
        }
        if (area <= max_area) {
            if (centers.size == centers.values.size())
                return {};
            centers.push({double(weighted_x) / weight, double(weighted_y) / weight});
        }
    }
    return centers;
}

std::optional<Pixel> dim_centroid(Image image, Pixel expected) {
    const double x = std::nearbyint(expected[0]), y = std::nearbyint(expected[1]);
    if (!(-6 <= x && x < image.width + 6 && -6 <= y && y < image.height + 6))
        return {};
    const Crop crop{std::max(0, int(x) - 14), std::max(0, int(y) - 14),
                    std::min(image.width, int(x) + 15), std::min(image.height, int(y) + 15)};
    std::array<int, 256> histogram{};
    for (int row = crop.top; row < crop.bottom; ++row)
        for (int col = crop.left; col < crop.right; ++col)
            ++histogram[image.row(row)[col]];
    const auto percentile = [&](double q) {
        const double index = ((crop.right - crop.left) * (crop.bottom - crop.top) - 1) * q;
        int lower = -1, count = 0;
        for (int i = 0; i < int(histogram.size()); ++i) {
            count += histogram[i];
            if (lower == -1 && count > int(index))
                lower = i;
            if (count > std::ceil(index))
                return lower + (index - std::floor(index)) * (i - lower);
        }
        return double(lower);
    };
    const double median = percentile(.5), high = percentile(.9);
    const double threshold = std::max({55., high + 18, median + 3 * (high - median)});
    std::optional<Pixel> best;
    if (threshold < 160)
        for (const auto &point : centroids(image, crop, std::ceil(threshold), 32)) {
            if (dist2(point, expected) >= 12 * 12)
                continue;
            if (best)
                return {};
            best = point;
        }
    return best;
}
std::optional<Crop> roi(Image image, Pixel expected) {
    const auto [x, y] = expected;
    if (!(-80 <= x && x < image.width + 80 && -80 <= y && y < image.height + 80))
        return {};
    const int col = std::nearbyint(x), row = std::nearbyint(y);
    return Crop{std::max(col - 160, 0), std::max(row - 160, 0), std::min(col + 161, image.width),
                std::min(row + 161, image.height)};
}
Crop isolated_bounds(Image image, Crop crop) {
    return {crop.left ? crop.left + Isolation : 0, crop.top ? crop.top + Isolation : 0,
            crop.right < image.width ? crop.right - Isolation : image.width,
            crop.bottom < image.height ? crop.bottom - Isolation : image.height};
}

void LedTracker::reset() {
    dark_ = {};
    resume_dark_ = {};
    resume_next_ = {};
    baselines_ = {};
    last_.reset();
    bearing.reset();
    time_ = last_time_ = -INFINITY;
    streak_ = 0;
}
int LedTracker::baseline_views() const {
    return std::count_if(baselines_.begin(), baselines_.end(), [](int n) { return n >= 5; });
}
std::optional<Fix> LedTracker::update(double t, const Images &images, bool illuminated,
                                      std::optional<Vector3> prior, bool resume) {
    require(std::isfinite(t) && t > time_, "Invalid IR exposure time");
    time_ = t;
    bearing.reset();
    const bool predicted = last_ && t - last_time_ < .15;
    auto fix = illuminated && prior ? associate(t, images, true, prior, resume, predicted, true)
                                    : std::nullopt;
    if (!fix)
        fix = associate(t, images, illuminated, prior, resume, predicted, false);
    else
        bearing.reset();
    if (!predicted || !illuminated || (!fix && streak_ < 3)) {
        streak_ = 0;
        last_.reset();
    }
    if (!fix)
        return {};
    last_ = fix->point;
    last_time_ = t;
    return ++streak_ >= 3 ? fix : std::nullopt;
}

std::optional<Fix> LedTracker::associate(double t, const Images &images, bool illuminated,
                                         std::optional<Vector3> prior, bool resume, bool predicted,
                                         bool cropped) {
    std::array<std::array<Vector3, 8>, 4> rays;
    std::array<size_t, 4> counts{};
    Bearing single{};
    int bearings = 0;
    for (size_t i = 0; i < images.size(); ++i) {
        const auto &camera = cameras_[i];
        const auto image = images[i];
        if (!image || (illuminated && baselines_[i] < 5))
            continue;
        std::optional<Pixel> expected;
        if (prior && (illuminated || resume) &&
            dot(subtract(*prior, camera.origin), camera.axes[2]) > 0)
            expected = camera.project(*prior);
        auto crop = cropped ? (expected ? roi(image, *expected) : std::nullopt)
                            : std::optional<Crop>(whole(image));
        if (!crop)
            continue;
        auto pixels = centroids(image, *crop);
        if (expected && pixels.size < pixels.values.size() && !close_to(*expected, pixels, 12))
            if (auto weak = dim_centroid(image, *expected))
                pixels.push(*weak);
        auto &dark = dark_[i];
        auto &shifted = resume_dark_[i];
        if (!illuminated) {
            ++baselines_[i];
            for (auto pixel : pixels) {
                if (resume && expected && dist2(pixel, *expected) < 144) {
                    shifted.values[resume_next_[i]++ % shifted.values.size()] = {
                        pixel[0] - (*expected)[0], pixel[1] - (*expected)[1]};
                    shifted.size = std::min(shifted.size + 1, shifted.values.size());
                }
                if (!close_to(pixel, dark, 8)) {
                    require(dark.size < dark.values.size(), "Too much movement during LED blink");
                    dark.push(pixel);
                }
            }
            continue;
        }
        const auto bounds = isolated_bounds(image, *crop);
        const auto last = predicted ? camera.project(*last_) : Pixel{};
        size_t eligible = 0;
        for (auto pixel : pixels) {
            const bool near_prior = expected && dist2(pixel, *expected) < 144;
            const bool novel = !close_to(pixel, dark, 12, true) &&
                               !(resume && expected &&
                                 close_to({pixel[0] - (*expected)[0], pixel[1] - (*expected)[1]},
                                          shifted, 4, true));
            const bool isolated =
                novel && std::count_if(pixels.begin(), pixels.end(), [&](Pixel other) {
                             return dist2(pixel, other) < Isolation * Isolation;
                         }) <= 2;
            const bool candidate =
                (isolated ||
                 ((!resume || novel) && (near_prior || (predicted && dist2(pixel, last) < 100)))) &&
                bounds.left <= pixel[0] && pixel[0] < bounds.right && bounds.top <= pixel[1] &&
                pixel[1] < bounds.bottom;
            if (!candidate && !(isolated && near_prior))
                continue;
            const auto ray = camera.direction(pixel);
            if (candidate) {
                if (ray && eligible < rays[i].size())
                    rays[i][counts[i]++] = *ray;
                ++eligible;
            }
            if (ray && isolated && near_prior) {
                ++bearings;
                single = {camera.origin, *ray};
            }
        }
        if (eligible > rays[i].size())
            counts[i] = 0;
    }

    struct Solution {
        Fix fix;
        unsigned mask;
    };
    std::array<Solution, 6 * 8 * 8> solutions;
    std::array<uint16_t, 6 * 8 * 8> solved;
    size_t size = 0, tried = 0;
    const auto &c = cameras_;
    const auto consider = [&](size_t a, size_t b, Vector3 u, Vector3 v) {
        const double uv = dot(u, v);
        if (1 - uv * uv < .0025)
            return;
        const auto sample = midpoint(c[a].origin, u, c[b].origin, v);
        if (std::min(sample.left, sample.right) <= .07 ||
            std::max(sample.left, sample.right) > 1.5 || sample.gap > .005)
            return;
        unsigned mask = 0;
        int views = 0;
        uint16_t key = 0;
        std::array<size_t, 4> chosen{};
        for (size_t i = 0; i < c.size(); ++i) {
            double best = INFINITY, along = 0;
            const auto offset = subtract(sample.point, c[i].origin);
            for (size_t j = 0; j < counts[i]; ++j) {
                const double length = dot(rays[i][j], offset);
                const double error = norm(subtract(offset, scale(rays[i][j], length)));
                if (error < best) {
                    best = error;
                    along = length;
                    chosen[i] = j;
                }
            }
            if (along > 0 && best <= .005) {
                mask |= 1U << i;
                key |= (chosen[i] + 1) << (4 * i);
                ++views;
            }
        }
        if (views < 2 ||
            std::find(solved.data(), solved.data() + tried, key) != solved.data() + tried)
            return;
        solved[tried++] = key;
        Vector3 point;
        if (views == 2) {
            const size_t i = __builtin_ctz(mask), j = __builtin_ctz(mask & (mask - 1));
            const auto left = rays[i][chosen[i]], right = rays[j][chosen[j]];
            if (std::abs(dot(left, right)) > 1 - 2. / 1600)
                return;
            point = midpoint(c[i].origin, left, c[j].origin, right).point;
        } else {
            Basis matrix{};
            Vector3 offset{};
            for (size_t i = 0; i < c.size(); ++i) {
                if (!(mask & (1U << i)))
                    continue;
                const auto ray = rays[i][chosen[i]];
                offset = add(offset, subtract(c[i].origin, scale(ray, dot(ray, c[i].origin))));
                for (size_t row = 0; row < 3; ++row)
                    for (size_t col = 0; col < 3; ++col)
                        matrix[row][col] += (row == col) - ray[row] * ray[col];
            }
            const auto fit = solve(matrix, offset);
            if (!fit)
                return;
            point = *fit;
        }
        const double limit = .025 + 3 * (t - last_time_);
        if (predicted && distance(point, *last_) > limit &&
            (!prior || distance(point, *prior) > limit))
            return;
        if (std::none_of(solutions.data(), solutions.data() + size, [&](const Solution &old) {
                return old.mask == mask && distance(old.fix.point, point) < .002;
            }))
            solutions[size++] = {{point, views}, mask};
    };
    for (size_t a = 0; a < c.size(); ++a)
        for (size_t b = a + 1; b < c.size(); ++b)
            for (size_t i = 0; i < counts[a]; ++i)
                for (size_t j = 0; j < counts[b]; ++j)
                    consider(a, b, rays[a][i], rays[b][j]);

    if (!size) {
        bearing = bearings == 1 ? std::optional<Bearing>(single) : std::nullopt;
        return {};
    }
    auto estimate = predicted ? last_ : std::nullopt;
    if (prior && std::any_of(solutions.data(), solutions.data() + size, [&](const Solution &s) {
            return distance(s.fix.point, *prior) < .10;
        }))
        estimate = prior;
    const auto error = [&](Fix fix) { return estimate ? distance(fix.point, *estimate) : 0.; };
    auto *end = solutions.data() + size;
    const auto best =
        std::min_element(solutions.data(), end, [&](const Solution &a, const Solution &b) {
            return a.fix.views != b.fix.views ? a.fix.views > b.fix.views
                                              : error(a.fix) < error(b.fix);
        })->fix;
    for (size_t i = 0; i < size; ++i) {
        const auto other = solutions[i].fix;
        if (other.views == best.views && distance(other.point, best.point) > .012 &&
            (!estimate || error(other) - error(best) < .015))
            return {};
    }
    return best;
}

uint8_t sample_gray(Image image, double x, double y) {
    if (!(x >= 0 && x < image.width - 1 && y >= 0 && y < image.height - 1))
        return 127;
    const float px = std::min(float(x), float(image.width - 2));
    const float py = std::min(float(y), float(image.height - 2));
    const int ix = px, iy = py;
    const float dx = px - ix, dy = py - iy;
    const auto *a = image.row(iy), *b = image.row(iy + 1);
    const float top = a[ix] * (1 - dx) + a[ix + 1] * dx;
    const float bottom = b[ix] * (1 - dx) + b[ix + 1] * dx;
    return std::nearbyint(top * (1 - dy) + bottom * dy);
}
std::optional<Landmarks> palm_stereo(const Cameras &c, const Landmarks &left,
                                     const Landmarks &right) {
    Landmarks points;
    std::array<double, 6> gaps;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto u = scale(left[i], 1 / std::max(norm(left[i]), 1e-12));
        const auto v = scale(right[i], 1 / std::max(norm(right[i]), 1e-12));
        const double uv = dot(u, v);
        if (1 - uv * uv < 1e-4)
            return {};
        const auto fit = midpoint(c[0].origin, u, c[1].origin, v);
        if (std::min(fit.left, fit.right) < .08 || std::max(fit.left, fit.right) > 1.6)
            return {};
        points[i] = fit.point;
        gaps[i] = fit.gap;
    }
    std::sort(gaps.begin(), gaps.end());
    return (gaps[2] + gaps[3]) / 2 <= .008 ? std::optional<Landmarks>(points) : std::nullopt;
}

std::optional<Basis> palm_rotation(Vector3 led, std::optional<Vector3> left,
                                   std::optional<Vector3> right, std::optional<Gravity> gravity) {
    if (!left && !right)
        return {};
    Vector3 span, reference{1, 0, 0};
    if (left && right) {
        span = subtract(*right, *left);
        if (!(.10 < norm(span) && norm(span) < .34))
            return {};
    } else {
        if (!gravity)
            return {};
        span = subtract(right ? *right : *left, led);
        reference = {right ? .095 : -.095, -.015, .075};
        if (std::abs(norm(span) - norm(reference)) > .045)
            return {};
    }
    if (gravity) {
        const auto horizontal = [](Vector3 up, Vector3 direction) -> std::optional<Basis> {
            const auto v = subtract(direction, scale(up, dot(up, direction)));
            if (norm(v) < .35 * norm(direction))
                return {};
            const auto x = unit(v);
            return Basis{x, up, cross(x, up)};
        };
        const auto src = horizontal((*gravity)[1], reference),
                   dst = horizontal((*gravity)[0], span);
        if (!src || !dst)
            return {};
        Basis rotation;
        for (size_t i = 0; i < 3; ++i) {
            Vector3 axis{};
            axis[i] = 1;
            rotation[i] = world(*dst, local(*src, axis));
        }
        return rotation;
    }
    const auto x = unit(span), back = subtract(scale(add(*left, *right), .5), led);
    auto z = subtract(back, scale(x, dot(x, back)));
    if (!(.025 < norm(z) && norm(z) < .14))
        return {};
    z = unit(z);
    return Basis{x, cross(z, x), z};
}

namespace {
using Patch = std::array<uint8_t, 320 * 320>;
using Patches = std::array<Patch, 2>;
using Observations = std::array<std::array<Pixel, 6>, 2>;

std::optional<Observations> features(const Patches &patches, Pixel center, int side, double size,
                                     const Infer &infer) {
    const auto coordinate = [size](double origin, int i) {
        return (origin + ((i + .5) / 128 - .5) * size) * 512 + 159.5;
    };
    for (double origin : center)
        if (coordinate(origin, 0) < 0 || coordinate(origin, 127) >= 319)
            return {};
    PalmCrops images;
    for (size_t eye = 0; eye < 2; ++eye) {
        const Image image{patches[eye].data(), 320, 320, 320};
        auto &crop = images[side > 0 ? eye : 1 - eye];
        double sum = 0, squares = 0;
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x) {
                const auto gray =
                    sample_gray(image, coordinate(center[0], x), coordinate(center[1], y));
                crop[y * 128 + (side > 0 ? x : 127 - x)] = gray;
                sum += gray;
                squares += gray * gray;
            }
        const double mean = sum / crop.size();
        if (squares / crop.size() - mean * mean < 25)
            return {};
    }
    const auto result = infer(images);
    for (const auto &feature : result)
        for (const auto &eye : feature)
            for (const auto &landmark : eye)
                for (float value : landmark)
                    require(std::isfinite(value), "Invalid palm network result");
    Observations observations;
    float uncertainty = 0;
    for (size_t eye = 0; eye < 2; ++eye)
        for (size_t i = 0; i < 6; ++i) {
            const auto &error = result[1][eye][17 + i];
            if (error[0] <= 0 || error[1] <= 0)
                return {};
            uncertainty += error[0] + error[1];
            const auto &point = result[0][eye][17 + i];
            observations[side > 0 ? eye : 1 - eye][i] = {(side * point[0] * float(size / 2)) +
                                                             center[0],
                                                         (point[1] * float(size / 2)) + center[1]};
        }
    return uncertainty / 24 <= .035f ? std::optional<Observations>(observations) : std::nullopt;
}

std::optional<Vector3> hand(const Cameras &c, const Patches &patches, Vector3 led, Vector3 right,
                            Vector3 up, int side, const Infer &infer) {
    for (const auto &[size, x, y] :
         {Vector3{.31, .065, .032}, Vector3{.31, .08, .05}, Vector3{.38, .073, .035}}) {
        const Pixel center{side * x, y};
        const auto obs = features(patches, center, side, size, infer);
        if (!obs)
            continue;
        const auto other =
            features(patches, {center[0] + .085 * size, y - .065 * size}, side, size, infer);
        if (!other)
            continue;
        std::array<Landmarks, 2> rays;
        std::array<double, 12> errors;
        for (size_t eye = 0; eye < 2; ++eye)
            for (size_t i = 0; i < 6; ++i) {
                const auto a = (*obs)[eye][i], b = (*other)[eye][i];
                errors[eye * 6 + i] = std::sqrt(dist2(a, b));
                const auto point =
                    add(led, add(scale(right, (a[0] + b[0]) / 2), scale(up, (a[1] + b[1]) / 2)));
                rays[eye][i] = subtract(point, c[eye].origin);
            }
        std::sort(errors.begin(), errors.end());
        if ((errors[5] + errors[6]) / 2 > .017)
            continue;
        const auto points = palm_stereo(c, rays[0], rays[1]);
        if (!points)
            continue;
        Vector3 palm{};
        for (auto point : *points)
            palm = add(palm, scale(point, 1. / 6));
        const double span = distance((*points)[1], (*points)[3]), from_led = distance(palm, led);
        if (.035 < span && span < .155 && .04 < from_led && from_led < .19)
            return palm;
    }
    return {};
}
} // namespace

void PalmBootstrap::reset() {
    previous_.reset();
    streak_ = 0;
}
std::optional<PalmPose>
PalmBootstrap::consistent(double time, double ir, std::optional<Vector3> led,
                          const std::function<std::optional<Basis>()> &pose) {
    require(std::isfinite(time) && time > last_time_, "Expected increasing exposure timestamps");
    last_time_ = time;
    if (!led || !std::isfinite(ir) || std::abs(time - ir) > .020) {
        reset();
        return {};
    }
    if (ir <= last_led_time_)
        return {};
    last_led_time_ = ir;
    const auto rotation = pose();
    if (!rotation) {
        reset();
        return {};
    }
    double trace = 0;
    if (previous_)
        for (size_t i = 0; i < 3; ++i)
            trace += dot(previous_->rotation[i], (*rotation)[i]);
    const bool consecutive = previous_ && time - previous_->time < .25 &&
                             distance(*led, previous_->led) < .08 &&
                             trace > 1 + 2 * std::cos(HalfPi * 25 / 90);
    streak_ = consecutive ? streak_ + 1 : 1;
    previous_ = PalmPose{time, *led, *rotation};
    return streak_ >= 3 ? previous_ : std::nullopt;
}
std::optional<PalmPose> PalmBootstrap::update(double time, double ir, Vector3 led,
                                              const Images &images, std::optional<Gravity> gravity,
                                              const Infer &infer) {
    return consistent(time, ir, led, [&]() -> std::optional<Basis> {
        if (gravity)
            for (auto up : *gravity)
                require(std::abs(norm(up) - 1) <= .00101, "Expected unit up vectors");
        const auto in_head = add(local(cal_.head, led), cal_.offset);
        const double length = norm(in_head);
        if (!(.10 < length && length < 1.4 && in_head[2] < -.03))
            return {};
        const auto forward = unit(in_head), horizontal = cross(forward, {0, 1, 0});
        if (norm(horizontal) < .1)
            return {};
        const auto right = world(cal_.head, unit(horizontal));
        const auto up = world(cal_.head, cross(forward, unit(horizontal)));

        Patches patches;
        for (size_t eye = 0; eye < 2; ++eye) {
            const auto &camera = cal_.cameras[eye];
            const auto image = images[eye];
            require(image && image.width == camera.width && image.height == camera.height,
                    "Unexpected tracking-camera image format");
            for (int y = 0; y < 320; ++y)
                for (int x = 0; x < 320; ++x) {
                    const float u = (x - 159.5f) / 512, v = (y - 159.5f) / 512;
                    std::array<float, 3> point;
                    for (size_t i = 0; i < 3; ++i)
                        point[i] = float(led[i]) + u * float(right[i]) + v * float(up[i]);
                    const auto pixel = project(camera, point);
                    patches[eye][y * 320 + x] = sample_gray(image, pixel[0], pixel[1]);
                }
        }
        const auto left = hand(cal_.cameras, patches, led, right, up, -1, infer);
        const auto second = hand(cal_.cameras, patches, led, right, up, 1, infer);
        return palm_rotation(led, left, second, gravity);
    });
}

struct PalmTask::Worker {
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<PalmJob> job;
    std::optional<PalmPose> result;
    std::exception_ptr error;
    bool pending = false, stopping = false;
    std::atomic<int> streak{0};
    PalmBootstrap bootstrap;
    std::thread thread;

    Worker(const Calibration &cal, const Infer &infer, int fd)
        : bootstrap(cal), thread([this, &cal, &infer, fd] {
              std::unique_lock lock(mutex);
              for (;;) {
                  wake.wait(lock, [&] { return job || stopping; });
                  if (stopping)
                      return;
                  auto work = std::move(*job);
                  job.reset();
                  lock.unlock();
                  try {
                      if (work.reset)
                          bootstrap.reset();
                      Images images{};
                      for (size_t n = 0; n < work.images.size(); ++n) {
                          const auto &c = cal.cameras[n];
                          require(work.images[n].size() == size_t(c.width) * c.height,
                                  "Unexpected stereo image size");
                          images[n] = {work.images[n].data(), c.width, c.height, c.width};
                      }
                      result = bootstrap.update(work.time, work.ir, work.led, images, work.gravity,
                                                infer);
                  } catch (...) {
                      error = std::current_exception();
                  }
                  streak.store(bootstrap.streak(), std::memory_order_relaxed);
                  lock.lock();
                  while (eventfd_write(fd, 1) < 0 && errno == EINTR) {
                  }
              }
          }) {}
};
PalmTask::PalmTask(const Calibration &cal, Infer infer, std::function<void()> interrupt)
    : complete_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)), cal_(cal), infer_(std::move(infer)),
      interrupt_(std::move(interrupt)) {
    if (!complete_)
        throw std::system_error(errno, std::generic_category(), "Opening palm completion signal");
}
PalmTask::~PalmTask() {
    stop();
}
bool PalmTask::pending() const {
    return worker_ && worker_->pending;
}
int PalmTask::streak() const {
    return worker_ ? worker_->streak.load(std::memory_order_relaxed) : 0;
}
void PalmTask::submit(PalmJob job) {
    require(!pending(), "Palm inference already pending");
    if (!worker_)
        worker_ = std::make_unique<Worker>(cal_, infer_, fd());
    const std::lock_guard lock(worker_->mutex);
    worker_->pending = true;
    worker_->job = std::move(job);
    worker_->wake.notify_one();
}
std::optional<PalmPose> PalmTask::harvest(double now, bool accept) {
    eventfd_t completed;
    int status;
    do {
        status = eventfd_read(fd(), &completed);
    } while (status < 0 && errno == EINTR);
    if (status < 0 || !worker_)
        return {};
    const std::lock_guard lock(worker_->mutex);
    worker_->pending = false;
    auto error = std::exchange(worker_->error, {});
    auto pose = std::exchange(worker_->result, {});
    if (accept && error)
        std::rethrow_exception(error);
    return accept && pose && 0 <= now - pose->time && now - pose->time < .45 ? pose : std::nullopt;
}
void PalmTask::stop() {
    if (!worker_)
        return;
    {
        const std::lock_guard lock(worker_->mutex);
        worker_->stopping = true;
        worker_->wake.notify_one();
    }
    if (interrupt_)
        interrupt_();
    worker_->thread.join();
    worker_.reset();
    harvest(0, false);
}
} // namespace ct::frame
