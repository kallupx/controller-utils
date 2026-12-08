#pragma once
#include <cstdint>

namespace ct {
constexpr int MinTrackpadSensitivity = 50, MaxTrackpadSensitivity = 200;
constexpr int DefaultTrackpadSensitivity = 100, TrackpadSensitivityStep = 10;

inline bool valid_trackpad_sensitivity(int64_t percent) {
    return percent >= MinTrackpadSensitivity && percent <= MaxTrackpadSensitivity &&
           (percent - MinTrackpadSensitivity) % TrackpadSensitivityStep == 0;
}
} // namespace ct
