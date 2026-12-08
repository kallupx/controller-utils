#include "mesh.h"
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace ct::ui {
uint64_t mesh_hash(const std::vector<Vertex> &vertices) {
    uint64_t hash = 14695981039346656037ULL;
    static_assert(offsetof(Vertex, normal) == 3 * sizeof(float));
    for (const auto &vertex : vertices) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(&vertex);
        for (size_t i = 0; i < 6 * sizeof(float); ++i)
            hash = (hash ^ bytes[i]) * 1099511628211ULL;
    }
    return hash;
}

Surface read_surface(std::istream &input, std::vector<Vertex> &vertices, uint64_t source_hash) {
    std::array<unsigned char, 28> header{};
    if (!input.read(reinterpret_cast<char *>(header.data()), header.size()) ||
        std::memcmp(header.data(), "CTAP0001", 8))
        throw std::runtime_error("invalid appearance header");
    const auto integer = [&](size_t offset, size_t size) {
        uint64_t value = 0;
        for (size_t i = 0; i < size; ++i)
            value |= uint64_t(header[offset + i]) << (8 * i);
        return value;
    };
    if (integer(8, 4) != vertices.size() || integer(20, 8) != source_hash)
        throw std::runtime_error("appearance does not match the controller geometry");
    Surface result;
    result.width = integer(12, 4);
    result.height = integer(16, 4);
    for (const auto size : {result.width, result.height})
        if (size < 64 || size > 2048 || (size & (size - 1)))
            throw std::runtime_error("appearance texture exceeds bounds");
    std::vector<std::array<float, 5>> coordinates(vertices.size());
    if (!input.read(reinterpret_cast<char *>(coordinates.data()),
                    coordinates.size() * sizeof(coordinates.front())))
        throw std::runtime_error("truncated appearance coordinates");
    for (size_t i = 0; i < vertices.size(); ++i) {
        auto &vertex = vertices[i];
        const auto &values = coordinates[i];
        for (const auto value : values)
            if (!std::isfinite(value))
                throw std::runtime_error("nonfinite appearance coordinate");
        const float norm = values[0] * values[0] + values[1] * values[1] + values[2] * values[2];
        if (std::abs(norm - 1) > 1e-3f || values[3] < 0 || values[3] > 1 || values[4] < 0 ||
            values[4] > 1)
            throw std::runtime_error("invalid appearance normal or UV");
        std::copy_n(values.data(), 3, vertex.normal);
        std::copy_n(values.data() + 3, 2, vertex.uv);
    }
    const size_t pixels = size_t(result.width) * result.height;
    std::vector<unsigned char> rgba(pixels * 4);
    for (auto *image : {&result.color, &result.normal}) {
        if (!input.read(reinterpret_cast<char *>(rgba.data()), rgba.size()))
            throw std::runtime_error("truncated appearance texture");
        image->resize(pixels * 3);
        for (size_t i = 0; i < pixels; ++i)
            std::copy_n(rgba.data() + 4 * i, 3, image->data() + 3 * i);
    }
    if (input.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("trailing appearance data");
    return result;
}

std::vector<Vertex> read_mesh(std::istream &input) {
    std::array<unsigned char, 84> header{};
    if (!input.read(reinterpret_cast<char *>(header.data()), header.size()))
        throw std::runtime_error("truncated STL header");
    const uint32_t count = uint32_t(header[80]) | uint32_t(header[81]) << 8 |
                           uint32_t(header[82]) << 16 | uint32_t(header[83]) << 24;
    if (!count || count > 100000)
        throw std::runtime_error("STL triangle count exceeds bounds");
    const uint32_t endian = 1;
    if (*reinterpret_cast<const unsigned char *>(&endian) != 1)
        throw std::runtime_error("STL requires a little-endian host");
    std::vector<Vertex> vertices;
    vertices.reserve(count * 3);
    std::vector<std::array<unsigned char, 50>> triangles(count);
    if (!input.read(reinterpret_cast<char *>(triangles.data()), count * triangles.front().size()))
        throw std::runtime_error("truncated STL triangle");
    for (const auto &bytes : triangles) {
        std::array<float, 12> values{};
        std::memcpy(values.data(), bytes.data(), 48);
        for (float value : values)
            if (!std::isfinite(value))
                throw std::runtime_error("nonfinite STL value");
        const float norm = values[0] * values[0] + values[1] * values[1] + values[2] * values[2];
        if (std::abs(norm - 1) > 1e-3f)
            throw std::runtime_error("STL normals must be unit length");
        for (int v = 0; v < 3; ++v) {
            Vertex vertex{};
            for (int axis = 0; axis < 3; ++axis) {
                vertex.normal[axis] = values[axis];
                vertex.position[axis] = values[3 + v * 3 + axis];
                if (std::abs(vertex.position[axis]) > .3f)
                    throw std::runtime_error("controller mesh must be in metres");
            }
            vertices.push_back(vertex);
        }
    }
    if (input.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("trailing STL data");
    return vertices;
}
IndexedMesh index_mesh(const std::vector<Vertex> &vertices) {
    struct Hash {
        size_t operator()(const Vertex &vertex) const {
            const auto *bytes = reinterpret_cast<const unsigned char *>(&vertex);
            size_t hash = 0;
            for (size_t i = 0; i < offsetof(Vertex, touchpad) + 1; ++i)
                hash = (hash ^ bytes[i]) * 1099511628211ULL;
            return hash;
        }
    };
    struct Equal {
        bool operator()(const Vertex &a, const Vertex &b) const {
            return std::memcmp(&a, &b, offsetof(Vertex, touchpad) + 1) == 0;
        }
    };
    IndexedMesh result;
    result.indices.reserve(vertices.size());
    std::unordered_map<Vertex, uint16_t, Hash, Equal> unique;
    for (auto vertex : vertices) {
        for (auto *values : {&vertex.position, &vertex.normal})
            for (auto &value : *values)
                if (value == 0)
                    value = 0;
        for (auto &value : vertex.uv)
            if (value == 0)
                value = 0;
        auto [it, inserted] = unique.try_emplace(vertex, result.vertices.size());
        if (inserted) {
            if (result.vertices.size() > UINT16_MAX)
                return {vertices, {}};
            result.vertices.push_back(vertex);
        }
        result.indices.push_back(it->second);
    }
    return result;
}
} // namespace ct::ui
