#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <istream>
#include <vector>

namespace ct::ui {
struct Vertex {
    float position[3], normal[3], uv[2]{};
    uint8_t part = 0, touchpad = 0;
};

struct Surface {
    uint32_t width = 0, height = 0;
    std::vector<unsigned char> color, normal;
};

struct IndexedMesh {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
};

uint64_t mesh_hash(const std::vector<Vertex> &vertices);
Surface read_surface(std::istream &input, std::vector<Vertex> &vertices, uint64_t source_hash);
std::vector<Vertex> read_mesh(std::istream &input);
IndexedMesh index_mesh(const std::vector<Vertex> &vertices);
} // namespace ct::ui
