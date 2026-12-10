#pragma once
#include <cerrno>
#include <stdexcept>
#include <system_error>

namespace ct {
inline void check_errno(long result, const char *operation) {
    if (result < 0)
        throw std::system_error(errno, std::generic_category(), operation);
}

class TimeoutError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};
class ConnectionError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};
} // namespace ct
