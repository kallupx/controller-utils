#pragma once
#include <cstdint>

namespace ct {
constexpr int MinPointerAngle = -30, MaxPointerAngle = 30, DefaultPointerAngle = -12;

inline bool valid_pointer_angle(int64_t degrees) {
    return degrees >= MinPointerAngle && degrees <= MaxPointerAngle;
}
} // namespace ct
