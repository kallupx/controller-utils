#pragma once

#include "platform/json.h"
#include "platform/linux/resource.h"
#include "tracking/math.h"
#include <functional>
#include <list>
#include <vector>

namespace ct::frame {
using Pixel = std::array<double, 2>;
using Basis = std::array<Vector3, 3>;
Vector3 local(const Basis &axes, const Vector3 &point);
Vector3 world(const Basis &axes, const Vector3 &point);

struct Camera {
    std::string serial;
    int width = 0, height = 0;
    Pixel focal{}, center{};
    std::array<double, 4> distortion{};
    Vector3 origin{};
    Basis axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    Pixel project(const Vector3 &point) const;
    std::optional<Vector3> direction(const Pixel &pixel) const;
};
using Cameras = std::array<Camera, 4>;
struct Calibration {
    Cameras cameras;
    Basis head;
    Vector3 offset;
};
Calibration calibration(json_object *packet, std::string_view headset = {});

struct Image {
    const uint8_t *data = nullptr;
    int width = 0, height = 0, stride = 0;
    explicit operator bool() const {
        return data;
    }
    const uint8_t *row(int y) const {
        return data + y * stride;
    }
};
using Images = std::array<Image, 4>;

class CameraFeed {
    struct Mapping;
    FileDescriptor socket_;
    std::list<Mapping> cache_;
    json::Tokener parser_ = json::tokener();
    uint64_t previous_ = 0;
    bool seen_ = false, scene_control_ = false, scene_ = true;
    json::Value receive(std::array<FileDescriptor, 4> &fds);
    bool send(std::string_view message);

  public:
    explicit CameraFeed(FileDescriptor socket);
    ~CameraFeed();
    int fd() const {
        return socket_.get();
    }
    std::optional<Calibration> handshake(std::string_view headset);
    bool frame(const Cameras &cameras, const std::function<void(bool, double, const Images &)> &use,
               bool want_scene);
    bool scene(bool want);
};

struct Crop {
    int left, top, right, bottom;
};
template <size_t N> struct Points {
    std::array<Pixel, N> values{};
    size_t size = 0;
    auto begin() const {
        return values.begin();
    }
    auto end() const {
        return begin() + size;
    }
    void push(Pixel point) {
        values[size++] = point;
    }
};
using Centers = Points<128>;
Centers centroids(Image image, Crop crop, int threshold = 160, int max_area = 100);
std::optional<Pixel> dim_centroid(Image image, Pixel expected);
std::optional<Crop> roi(Image image, Pixel expected);
Crop isolated_bounds(Image image, Crop crop);

struct Fix {
    Vector3 point;
    int views;
};
struct Bearing {
    Vector3 origin, direction;
};
class LedTracker {
    const Cameras &cameras_;
    std::array<Points<512>, 4> dark_{};
    std::array<Points<128>, 4> resume_dark_{};
    std::array<size_t, 4> resume_next_{};
    std::array<int, 4> baselines_{};
    std::optional<Vector3> last_;
    double time_ = -INFINITY, last_time_ = -INFINITY;
    int streak_ = 0;
    std::optional<Fix> associate(double t, const Images &images, bool illuminated,
                                 std::optional<Vector3> prior, bool resume, bool predicted,
                                 bool cropped);

  public:
    explicit LedTracker(const Cameras &cameras) : cameras_(cameras) {}
    void reset();
    int baseline_views() const;
    std::optional<Bearing> bearing;
    std::optional<Fix> update(double t, const Images &images, bool illuminated,
                              std::optional<Vector3> prior = {}, bool resume = false);
};

using Gravity = std::array<Vector3, 2>;
using PalmCrops = std::array<std::array<uint8_t, 128 * 128>, 2>;
using PalmFeatures = std::array<std::array<std::array<std::array<float, 3>, 23>, 2>, 4>;
using Infer = std::function<PalmFeatures(const PalmCrops &)>;
struct PalmPose {
    double time;
    Vector3 led;
    Basis rotation;
};
uint8_t sample_gray(Image image, double x, double y);
using Landmarks = std::array<Vector3, 6>;
std::optional<Landmarks> palm_stereo(const Cameras &cameras, const Landmarks &left,
                                     const Landmarks &right);
std::optional<Basis> palm_rotation(Vector3 led, std::optional<Vector3> left,
                                   std::optional<Vector3> right, std::optional<Gravity> gravity);

class PalmBootstrap {
    const Calibration &cal_;
    std::optional<PalmPose> previous_;
    double last_time_ = -INFINITY, last_led_time_ = -INFINITY;
    int streak_ = 0;

  public:
    explicit PalmBootstrap(const Calibration &cal) : cal_(cal) {}
    void reset();
    int streak() const {
        return streak_;
    }
    std::optional<PalmPose> consistent(double time, double ir, std::optional<Vector3> led,
                                       const std::function<std::optional<Basis>()> &pose);
    std::optional<PalmPose> update(double time, double ir, Vector3 led, const Images &images,
                                   std::optional<Gravity> gravity, const Infer &infer);
};

struct PalmJob {
    double time = 0, ir = 0;
    Vector3 led{};
    std::optional<Gravity> gravity;
    std::array<std::vector<uint8_t>, 2> images;
    bool reset = false;
};
class PalmTask {
    struct Worker;
    FileDescriptor complete_;
    const Calibration &cal_;
    Infer infer_;
    std::function<void()> interrupt_;
    std::unique_ptr<Worker> worker_;

  public:
    PalmTask(const Calibration &cal, Infer infer, std::function<void()> interrupt);
    ~PalmTask();
    int fd() const {
        return complete_.get();
    }
    bool pending() const;
    int streak() const;
    void submit(PalmJob job);
    std::optional<PalmPose> harvest(double now, bool accept);
    void stop();
};
} // namespace ct::frame
