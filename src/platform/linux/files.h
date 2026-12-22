#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace ct {
std::string read_file(const std::filesystem::path &path, size_t limit);
std::string read_file(int descriptor, size_t limit);
std::string sha256_bytes(const void *data, size_t size);
void validate_filename(std::string_view name);
void write_all(int descriptor, std::string_view bytes);
void atomic_replace(int directory, const std::string &name, std::string_view bytes, uint32_t mode,
                    const std::function<void(const std::string &, int)> &verify = {});
void atomic_write(const std::filesystem::path &path, const std::string &contents,
                  uint32_t mode = 0600);
} // namespace ct
