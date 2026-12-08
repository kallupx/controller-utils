#pragma once
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <unistd.h>
#include <vector>

namespace ct::test {
struct Test {
    const char *name;
    void (*run)();
};

inline auto &tests() {
    static std::vector<Test> list;
    return list;
}

struct Register {
    Register(const char *name, void (*run)()) {
        tests().push_back({name, run});
    }
};

struct Failure {
    std::string message;
};

[[noreturn]] inline void fail(const char *file, int line, const char *condition) {
    throw Failure{std::string(file) + ":" + std::to_string(line) + ": " + condition};
}

class TempDir {
  public:
    const std::filesystem::path path;
    explicit TempDir(std::string prefix = "test") : path(create(std::move(prefix))) {}
    TempDir(const TempDir &) = delete;
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

  private:
    static std::filesystem::path create(std::string prefix) {
        auto pattern = (std::filesystem::current_path() / "build" / (prefix + "-XXXXXX")).string();
        if (!mkdtemp(pattern.data()))
            throw std::system_error(errno, std::generic_category(), "mkdtemp");
        return pattern;
    }
};

inline size_t fd_count() {
    return std::distance(std::filesystem::directory_iterator("/proc/self/fd"),
                         std::filesystem::directory_iterator());
}

inline thread_local bool wrap_optical = false;
inline thread_local uint16_t debugger_port = 0;
class ScopedWrapOptical {
    const bool previous = wrap_optical;

  public:
    ScopedWrapOptical() {
        wrap_optical = true;
    }
    ScopedWrapOptical(const ScopedWrapOptical &) = delete;
    ~ScopedWrapOptical() {
        wrap_optical = previous;
    }
};

inline void (*cleanup)() = nullptr;
} // namespace ct::test

#define TEST(suite, name)                                                                          \
    static void suite##_##name();                                                                  \
    static const ct::test::Register register_##suite##_##name(#suite "." #name, suite##_##name);   \
    static void suite##_##name()

#define CHECK(...)                                                                                 \
    do {                                                                                           \
        if (!(__VA_ARGS__))                                                                        \
            ct::test::fail(__FILE__, __LINE__, #__VA_ARGS__);                                      \
    } while (false)
#define CHECK_EQ(actual, expected) CHECK((actual) == (expected))
#define CHECK_NEAR(actual, expected, tolerance)                                                    \
    CHECK(std::abs((actual) - (expected)) <= (tolerance))
#define CHECK_THROWS(exception, ...)                                                               \
    do {                                                                                           \
        bool caught = false;                                                                       \
        try {                                                                                      \
            (void)(__VA_ARGS__);                                                                   \
        } catch (const exception &) {                                                              \
            caught = true;                                                                         \
        }                                                                                          \
        CHECK(caught && "expected " #exception " from " #__VA_ARGS__);                             \
    } while (false)
