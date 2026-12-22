#pragma once
#include <cstdint>
#include <string>

namespace ct {
constexpr int MinShortHoldMs = 200, MaxShortHoldMs = 2000, ShortHoldStepMs = 100;
constexpr int DefaultShortHoldMs = 1000;
constexpr int MinLongHoldMs = 500, MaxLongHoldMs = 10000, LongHoldStepMs = 100;
constexpr int DefaultLongHoldMs = 5000;

struct HoldTimings {
    int short_hold_ms = DefaultShortHoldMs;
    int long_hold_ms = DefaultLongHoldMs;
    double short_seconds() const {
        return short_hold_ms / 1000.;
    }
    double long_seconds() const {
        return long_hold_ms / 1000.;
    }
};

inline bool valid_short_hold(int64_t milliseconds) {
    return milliseconds >= MinShortHoldMs && milliseconds <= MaxShortHoldMs &&
           (milliseconds - MinShortHoldMs) % ShortHoldStepMs == 0;
}

inline bool valid_long_hold(int64_t milliseconds) {
    return milliseconds >= MinLongHoldMs && milliseconds <= MaxLongHoldMs &&
           (milliseconds - MinLongHoldMs) % LongHoldStepMs == 0;
}

inline bool valid_hold_durations(int64_t short_hold_ms, int64_t long_hold_ms) {
    return valid_short_hold(short_hold_ms) && valid_long_hold(long_hold_ms) &&
           short_hold_ms < long_hold_ms;
}

inline std::string hold_duration_seconds(int milliseconds) {
    std::string result = std::to_string(milliseconds / 1000);
    const int remainder = milliseconds % 1000;
    if (remainder) {
        std::string fraction = std::to_string(remainder + 1000).substr(1);
        while (!fraction.empty() && fraction.back() == '0')
            fraction.pop_back();
        result += "." + fraction;
    }
    return result;
}

inline std::string hold_duration_hint(int milliseconds) {
    return hold_duration_seconds(milliseconds) + (milliseconds == 1000 ? " second" : " seconds");
}
} // namespace ct
