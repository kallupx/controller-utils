#include "test_harness.h"
#include "controller/sensor_clock.h"
#include "tracking/orientation.h"
#include <limits>

using namespace ct;

TEST(sensor_clock, wraps_and_rejects_bad_samples_before_mutating) {
    for (const auto modulus : {uint64_t(1) << 21, uint64_t(1) << 32}) {
        SensorClock clock;
        CHECK(!clock.add(modulus - 32, 1, modulus));
        CHECK(!clock.add(32, 1.02, modulus));
        CHECK(!clock.add(32, 1.03, modulus));
        CHECK_EQ(clock.elapsed, 64u);
        CHECK_THROWS(std::invalid_argument, clock.add(16, 1.03, modulus));
        CHECK_THROWS(std::invalid_argument, clock.add(modulus, 1.04, modulus));
        CHECK_THROWS(std::invalid_argument, clock.add(40, 1.02, modulus));
        CHECK_THROWS(std::invalid_argument, clock.add(40, 2.03, modulus));
        CHECK_THROWS(std::invalid_argument,
                     clock.add(40, 1.04, modulus ^ ((1ull << 21) | (1ull << 32))));
        CHECK(!clock.add(40, 1.04, modulus));
        CHECK_EQ(clock.elapsed, 72u);
        CHECK_EQ(clock.points.size(), 3u);
    }
    CHECK_THROWS(std::invalid_argument, SensorClock{}.add(0, 1, 128));
    for (auto received : {std::numeric_limits<double>::quiet_NaN(), INFINITY * 1.})
        CHECK_THROWS(std::invalid_argument, SensorClock{}.add(0, received));
}

TEST(sensor_clock, drift_jitter_slew_and_sustained_latency) {
    constexpr double rate = 1.052, interval = .0075;
    for (double duration : {1., 3.}) {
        for (double delay : {.09, .5, .9}) {
            SensorClock clock;
            const auto onset = unsigned(duration / interval);
            std::optional<double> last;
            for (unsigned i = 0; i < onset + 130; ++i) {
                const auto tick = uint64_t(std::llround(i * interval * 1.e6 / rate));
                const double capture = 100 + i * interval;
                const double received =
                    i < onset
                        ? capture
                        : std::max(capture, 100 + onset * interval + delay + (i - onset) * .0001);
                const auto mapped = clock.add(tick, received);
                if (i < 99) {
                    CHECK(!mapped);
                    continue;
                }
                CHECK(mapped && clock.scale);
                if (i < onset)
                    CHECK_NEAR(*mapped, capture, 1e-6);
                if (last)
                    CHECK_NEAR(*mapped - *last, interval, .0021);
                last = mapped;
            }
            CHECK_NEAR(*clock.scale, rate, .01);
            CHECK_NEAR(*last, 100 + (onset + 129) * interval, .025);
        }
    }
    for (const bool warm : {false, true}) {
        SensorClock clock;
        if (warm) {
            clock.scale = rate;
            clock.offset = 100.025;
        }
        std::optional<double> last;
        for (unsigned i = 0; i < 750; ++i) {
            const auto tick = uint64_t(i) * 3801;
            const double capture = 100 + tick * rate * 1e-6;
            const double jitter = (i % 3) * .0004;
            const auto mapped = clock.add(tick, capture + jitter + (i >= 130 && !warm ? .06 : 0));
            if (last)
                CHECK_NEAR(*mapped - *last, .004, .0011);
            last = mapped;
        }
        CHECK_EQ(clock.points.size(), 512u);
        CHECK_NEAR(*clock.scale, rate, .001);
        CHECK_NEAR(*clock.offset, warm ? 100. : 100.06, .002);
    }
    for (const double bad_rate : {.79, 1.21}) {
        SensorClock clock;
        for (unsigned i = 0; i < 99; ++i)
            CHECK(!clock.add(i * 10000, 100 + i * .01 * bad_rate));
        CHECK_THROWS(std::invalid_argument, clock.add(990000, 100 + .99 * bad_rate));
    }
}

TEST(tracking_math, quaternion_order_pose_roundtrips_and_validation) {
    const double s = std::sqrt(.5);
    const Quaternion identity{1, 0, 0, 0}, x{s, s, 0, 0}, y{s, 0, s, 0};
    const Vector3 forward{0, 0, -1}, lifted{0, 1, 0};
    CHECK_NEAR(distance(rotate(x, forward), lifted), 0, 1e-12);
    CHECK_NEAR(distance(rotate(multiply(x, y), forward), {-1, 0, 0}), 0, 1e-12);
    CHECK_NEAR(distance(rotate(multiply(y, x), forward), lifted), 0, 1e-12);
    CHECK_EQ(integrate(identity, {}, .01), identity);
    CHECK_NEAR(dot(integrate(identity, {50, 0, 0}, .02), {std::cos(.5), std::sin(.5), 0, 0}), 1,
               1e-12);
    CHECK_NEAR(dot(integrate(y, {50, 0, 0}, .02), multiply(y, {std::cos(.5), std::sin(.5), 0, 0})),
               1, 1e-12);
    for (auto dt : {0., .05})
        CHECK_THROWS(std::invalid_argument, integrate(identity, {}, dt));
    CHECK_THROWS(std::invalid_argument, integrate({2, 0, 0, 0}, {}, .01));
    CHECK_THROWS(std::invalid_argument, integrate(identity, {101, 0, 0}, .01));
    const Vector3 translation{1, 2, 3}, point{.5, -1, 2};
    const auto pose = rigid_pose(y, translation);
    CHECK_NEAR(distance(transform_point(pose, point), {3, 1, 2.5}), 0, 1e-12);
    for (const auto &rotation :
         {x, y, Quaternion{0, 1, 0, 0}, Quaternion{0, 0, 1, 0}, Quaternion{0, 0, 0, 1}}) {
        const auto transform = rigid_pose(rotation, translation);
        CHECK_NEAR(std::abs(dot(quaternion(transform), rotation)), 1, 1e-12);
        CHECK_NEAR(
            distance(transform_point(inverse_pose(transform), transform_point(transform, point)),
                     point),
            0, 1e-12);
    }
    auto reflected = rigid_pose(identity, {});
    reflected[0] = -1;
    CHECK_THROWS(std::invalid_argument, inverse_pose(reflected));
}

TEST(tracking_math, pose_history_interpolation_capacity_and_discontinuities) {
    const Quaternion identity{1, 0, 0, 0};
    PoseHistory history;
    for (unsigned i = 0; i < 270; ++i)
        history.add(10 + .01 * i,
                    rigid_pose({std::cos(i * .001), 0, std::sin(i * .001), 0}, {.001 * i, 1.6, 0}));
    CHECK_EQ(history.samples.size(), 256u);
    CHECK(!history.at(10.13));
    CHECK(!history.at(12.70));
    const auto interpolated = history.at(12.685);
    CHECK(interpolated);
    CHECK_NEAR(distance(translation(*interpolated), {.2685, 1.6, 0}), 0, 1e-12);
    CHECK_NEAR((*interpolated)[2], std::sin(.537), 1e-12);
    CHECK_THROWS(std::invalid_argument, history.add(12.69, std::nullopt));
    history.add(13, std::nullopt);
    CHECK(!history.at(12.69) && history.samples.empty());

    for (const auto &sample :
         {PoseHistory::Sample{1.06, rigid_pose(identity, {}), identity},
          PoseHistory::Sample{1.04, rigid_pose(identity, {.21, 0, 0}), identity},
          PoseHistory::Sample{1.04, rigid_pose({0, 1, 0, 0}, {}), {0, 1, 0, 0}}}) {
        PoseHistory discontinuous;
        discontinuous.add(1, rigid_pose(identity, {}));
        discontinuous.add(sample.time, sample.pose);
        CHECK(!discontinuous.at(1.02));
    }
}

TEST(tracking_math, orientation_bias_alignment_and_clock_recovery) {
    BodyCalibration calibration{1, "TEST1234", {{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}}, {0, 0, .01}};
    CHECK_THROWS(std::invalid_argument, OrientationFilter(calibration, "OTHER", {}));
    CHECK_THROWS(std::invalid_argument, OrientationFilter(calibration, "TEST1234", {.2, 0, 0}));
    OrientationFilter filter(calibration, "TEST1234", {});
    const auto head = rigid_pose({std::cos(.25), 0, std::sin(.25), 0}, {});
    ControllerReport imu;
    imu.acceleration = {10, 0, 0};
    imu.angular_velocity = calibration.gyro_bias_report_rad_s;
    for (unsigned i = 0; i < 110; ++i) {
        imu.sensor_tick = i * 5000;
        filter.sample(imu, 10 + i * .005, 2, head);
    }
    CHECK(filter.orientation && filter.recenter_time && filter.orientation_time);
    CHECK_NEAR(distance(filter.acceleration_bias, {0, 10 - 9.80665, 0}), 0, 1e-10);
    CHECK_NEAR(std::abs(dot(*filter.orientation, quaternion(head))), 1, 1e-10);
    CHECK_NEAR(*filter.orientation_time, 12.545, 1e-10);
    const auto previous = filter.orientation;
    filter.sample(imu, 10.547, 2, head);
    CHECK_EQ(filter.orientation, previous);
    imu.clock_modulus = uint64_t(1) << 21;
    imu.sensor_tick = 0;
    filter.sample(imu, 10.60, 2, head);
    CHECK_EQ(filter.imu_recoveries, 1u);
    CHECK_EQ(filter.orientation, previous);
    CHECK(filter.history.samples.size() == 1);
    imu.angular_velocity[0] = 100;
    CHECK_THROWS(std::invalid_argument, filter.sample(imu, 10.605, 2, head));
}
