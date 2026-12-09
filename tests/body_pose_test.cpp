#include "test_harness.h"
#include "ui/body_pose.h"
#include <cassert>
#include <limits>

TEST(body_pose, behavior) {
    ct::ui::BodyPose pose;
    assert(!pose.fresh(.01));
    const ct::BodyPoseMessage input{
        10, 10.05, {1, 2, 3}, 10.05, {0.7071067811865476, 0, 0, 0.7071067811865476}};
    pose = ct::ui::body_pose(input, pose);
    auto point = ct::transform(pose.model, {1, 0, 0});
    assert(std::abs(point[0] - 1) < 1e-5 && std::abs(point[1] - 3) < 1e-5 &&
           std::abs(point[2] - 3) < 1e-5);
    assert(pose.fresh(10.06));
    assert(!pose.fresh(10.16) && !pose.fresh(10.01));
    assert(pose.fresh(10.8, 1.) && !pose.fresh(11.1, 1.));
    auto predicted = pose;
    predicted.position_time = predicted.orientation_time = 10.8;
    assert(predicted.fresh(10.81));
    predicted.position_time = 10.7;
    assert(!predicted.fresh(10.81));
    predicted.position_time = predicted.orientation_time = 610;
    assert(predicted.fresh(610.01));
    predicted.orientation_time = 609.9;
    assert(!predicted.fresh(610.01));
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const ct::BodyPoseMessage &invalid : {
             input,
             ct::BodyPoseMessage{11, 11, {1, 2, 3}, 11, {2, 0, 0, 0}},
             ct::BodyPoseMessage{11, 11, {nan, 2, 3}, 11, {1, 0, 0, 0}},
             ct::BodyPoseMessage{11, 11, {25, 2, 3}, 11, {1, 0, 0, 0}},
             ct::BodyPoseMessage{12, 11, {1, 2, 3}, 11, {1, 0, 0, 0}},
         }) {
        CHECK_THROWS(std::runtime_error, (void)ct::ui::body_pose(invalid, pose));
        assert(pose.optical_time == 10 && pose.orientation_time == 10.05);
    }
    const auto native = ct::ui::body_pose({20, 20, {1, 2, 3}, 20, {1, 0, 0, 0}});
    auto origin = ct::identity();
    origin[12] = 4;
    assert(native.in_standing(origin).model[12] == 5);
    origin[12] = -2;
    assert(native.in_standing(origin).model[12] == -1 && native.model[12] == 1);
}
