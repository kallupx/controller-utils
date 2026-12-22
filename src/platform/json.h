#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <json-c/json.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ct::json {
struct Delete {
    void operator()(json_object *object) const {
        if (object)
            json_object_put(object);
    }
};
using Value = std::unique_ptr<json_object, Delete>;
using Tokener = std::unique_ptr<json_tokener, decltype(&json_tokener_free)>;
Tokener tokener();
Value parse(std::string_view text, size_t limit = 131072);
Value parse(json_tokener *parser, std::string_view text, size_t limit);
std::string encode(json_object *object, size_t limit = 131072);
json_object *field(json_object *object, const char *key);
json_object *find(json_object *object, const char *key);
double number(json_object *object);
int64_t integer(json_object *object);
bool boolean(json_object *object);
std::string string(json_object *object);
size_t array_size(json_object *object);
json_object *item(json_object *object, size_t index);
void set(json_object *object, const char *key, bool value);
void set(json_object *object, const char *key, int value);
void set(json_object *object, const char *key, uint64_t value);
void set(json_object *object, const char *key, double value);
void set(json_object *object, const char *key, std::string_view value);
void set(json_object *object, const char *key, Value value);
inline void set(json_object *object, const char *key, const char *value) {
    set(object, key, std::string_view(value));
}
json_object *value(std::optional<double> number);
template <size_t N> std::array<double, N> numbers(json_object *object) {
    if (array_size(object) != N)
        throw std::invalid_argument("unexpected vector size");
    std::array<double, N> result{};
    for (size_t i = 0; i < N; ++i)
        result[i] = number(item(object, i));
    return result;
}
template <size_t N> json_object *value(const std::array<double, N> &values) {
    auto result = json_object_new_array_ext(N);
    for (double v : values)
        json_object_array_add(result, json_object_new_double(v));
    return result;
}
} // namespace ct::json
