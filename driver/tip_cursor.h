#pragma once
#include "interaction/pointer_angle.h"
#include "interaction/pointer_math.h"
#include "interaction/trackpad_sensitivity.h"

namespace ct {
// Move only the native Pointer action pose. The tracked device's real pose stays
// available to the compositor for spatial window dragging.
struct TipCursor {
    Matrix anchor = identity();
    std::array<float, 2> first{}, angle{};
    PadMotionFilter motion;
    bool touching = false, active = false;

    static Matrix offset(int degrees = DefaultPointerAngle) {
        const float radians = degrees * .017453292519943295f;
        const float c = std::cos(radians), s = std::sin(radians);
        auto result = identity();
        result[5] = result[10] = c;
        result[6] = s;
        result[9] = -s;
        result[13] = -.001f;
        result[14] = -.006f;
        return result;
    }
    const Matrix &pointer_offset(int degrees) {
        if (degrees != offset_degrees) {
            base = offset(degrees);
            offset_degrees = degrees;
        }
        return base;
    }
    void reset() {
        touching = active = false;
        angle = {};
        motion.reset();
    }
    Matrix update(const Matrix &body, float x, float y, double time, bool touch, bool held,
                  int degrees, int sensitivity_percent = DefaultTrackpadSensitivity) {
        const auto &base = pointer_offset(degrees);
        if (!touch) {
            touching = false;
            motion.reset();
            if (!active || !held) {
                reset();
                return base;
            }
        } else {
            if (!touching) {
                first = {x, y};
                touching = true;
            }
            if (!active && std::hypot(x - first[0], y - first[1]) > .045f) {
                anchor = body;
                angle = {};
                active = true;
                motion.reset();
            }
        }
        if (!active)
            return base;
        const auto delta = motion.update(x, y, time, touch);
        const float gain = .7f * (sensitivity_percent / 100.f);
        for (int i = 0; i < 2; ++i)
            angle[i] = std::clamp(angle[i] + delta[i] * gain, -1.2f, 1.2f);
        const float cy = std::cos(angle[0]), sy = std::sin(angle[0]);
        const float cp = std::cos(angle[1]), sp = std::sin(angle[1]);
        // Positive pad X/Y turns the fixed world ray right/up. Rotation is
        // bounded relative to the captured ray, so swipes cannot wrap behind it.
        const Matrix turn{cy,       0,   sy,      0, -sy * sp, cp, cy * sp, 0,
                          -sy * cp, -sp, cy * cp, 0, 0,        0,  0,       1};
        // Keep the captured controller pose and swipe so angle edits apply during a held cursor.
        return multiply(multiply(inverse_rigid(body), anchor), multiply(base, turn));
    }

  private:
    int offset_degrees = DefaultPointerAngle;
    Matrix base = offset();
};
} // namespace ct
