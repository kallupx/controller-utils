#pragma once
#include "mesh.h"
#include "interaction/pose_math.h"

namespace ct::ui {
struct ButtonAnimation {
    static constexpr std::array<uint32_t, 14> masks{
        1, 2, 4, 8, 0x10000, 0x40, 0x4000, 0x10, 0x80000, 0x200, 0x20000, 0x80, 0x40000, 0x100};
    std::array<Point, 14> travel{};
    Point dpad_pivot{};
    std::array<Point, 4> analog_pivots{};
    std::array<std::array<float, 6>, 2> pad_mapping{};
    std::array<Matrix, 20> poses{};
    std::array<float, 18> pressed{};
    std::array<float, 8> analog{};
    double last_frame = 0;

    uint32_t last_buttons = 0;
    std::array<std::array<float, 2>, 3> last_analog{};
    bool settled = false;

    ButtonAnimation();
    void load(std::istream &input, std::vector<Vertex> &vertices, uint64_t source_hash);
    void update(uint32_t buttons, const std::array<float, 2> &triggers,
                const std::array<float, 2> &left_stick, const std::array<float, 2> &right_stick,
                double input_time, double now, bool visible);
};
} // namespace ct::ui
