#include "process.h"
#include "error.h"
#include <algorithm>
#include <charconv>
#include <climits>
#include <stdexcept>
#include <sys/sysmacros.h>

namespace ct {
namespace {
class ChangingMappings : public std::invalid_argument {
  public:
    ChangingMappings() : std::invalid_argument("native process mappings changed during read") {}
};
constexpr std::string_view MapSpace = " \t\r\f\v";
std::string_view token(std::string_view &line) {
    const auto start = line.find_first_not_of(MapSpace);
    if (start == line.npos) {
        line = {};
        return {};
    }
    line.remove_prefix(start);
    const auto end = line.find_first_of(MapSpace);
    const auto field = line.substr(0, end);
    line.remove_prefix(field.size());
    return field;
}
uint64_t number(std::string_view text, int base) {
    if (text.empty())
        throw std::invalid_argument("invalid native process field");
    uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        throw std::invalid_argument("invalid native process field");
    return value;
}
} // namespace
bool MemoryMapping::contains(uintptr_t address, size_t size) const {
    return size && address >= first && address < last && size <= last - address;
}
std::vector<MemoryMapping> process_mappings(std::string bytes) {
    constexpr size_t MappingLimit = 65536;
    const auto source = std::make_shared<const std::string>(std::move(bytes));
    std::string_view text(*source);
    std::vector<MemoryMapping> result;
    result.reserve(std::min(MappingLimit, size_t(std::count(text.begin(), text.end(), '\n')) + 1));
    while (!text.empty()) {
        const auto newline = text.find('\n');
        auto line = text.substr(0, newline);
        text.remove_prefix(newline == text.npos ? text.size() : newline + 1);
        const auto addresses = token(line), permissions = token(line), offset = token(line),
                   device = token(line), inode = token(line);
        const auto dash = addresses.find('-'), colon = device.find(':');
        if (dash == std::string_view::npos || colon == std::string_view::npos ||
            permissions.size() != 4 || (permissions[0] != 'r' && permissions[0] != '-') ||
            (permissions[1] != 'w' && permissions[1] != '-') ||
            (permissions[2] != 'x' && permissions[2] != '-') ||
            (permissions[3] != 'p' && permissions[3] != 's'))
            throw std::invalid_argument("invalid native process mapping");
        const auto first = number(addresses.substr(0, dash), 16),
                   last = number(addresses.substr(dash + 1), 16);
        const auto major_id = number(device.substr(0, colon), 16),
                   minor_id = number(device.substr(colon + 1), 16);
        if (first >= last || first > UINTPTR_MAX || last > UINTPTR_MAX || major_id > UINT_MAX ||
            minor_id > UINT_MAX)
            throw std::invalid_argument("invalid native process mapping bounds");
        const auto start = line.find_first_not_of(' ');
        const auto path = start == line.npos ? std::string_view{} : line.substr(start);
        if (!result.empty() && first < result.back().last)
            throw ChangingMappings();
        if (result.size() == MappingLimit)
            throw std::invalid_argument("native process mapping limit exceeded");
        result.push_back({uintptr_t(first), uintptr_t(last), uintptr_t(number(offset, 16)),
                          makedev(unsigned(major_id), unsigned(minor_id)), number(inode, 10),
                          permissions[0] == 'r', permissions[1] == 'w', permissions[2] == 'x', path,
                          permissions[3] == 'p', source});
    }
    if (result.empty())
        throw ConnectionError("Steam process mappings are unavailable.");
    return result;
}
} // namespace ct
