#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <sys/types.h>

namespace ct {
struct MemoryMapping {
    uintptr_t first, last, offset;
    dev_t device;
    uint64_t inode;
    bool readable, writable, executable;
    std::string_view path;
    bool private_mapping = true;
    std::shared_ptr<const std::string> source{};
    bool contains(uintptr_t address, size_t size) const;
};
std::vector<MemoryMapping> process_mappings(std::string text);
} // namespace ct
