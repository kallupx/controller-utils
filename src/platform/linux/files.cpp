#include "files.h"
#include "error.h"
#include "resource.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <unistd.h>

namespace ct {
std::string sha256_bytes(const void *data, size_t size) {
    if (!data && size)
        throw std::invalid_argument("invalid digest input");
    std::array<unsigned char, 32> digest{};
    unsigned length = 0;
    if (EVP_Digest(data, size, digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != digest.size())
        throw std::runtime_error("cannot calculate SHA-256");
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto byte : digest) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}
std::string read_file(const std::filesystem::path &path, size_t limit) {
    const FileDescriptor descriptor(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!descriptor)
        throw std::system_error(errno, std::generic_category(), "open " + path.string());
    return read_file(descriptor.get(), limit);
}
std::string read_file(int descriptor, size_t limit) {
    struct stat info{};
    check_errno(fstat(descriptor, &info), "read file identity");
    if (!S_ISREG(info.st_mode))
        throw std::invalid_argument("expected a regular file");
    if (info.st_size < 0 || uint64_t(info.st_size) > limit)
        throw std::invalid_argument("file exceeds its size limit");
    std::string result;
    result.reserve(size_t(info.st_size));
    std::array<char, 16384> buffer;
    for (;;) {
        const auto remaining = limit - result.size();
        const auto length = remaining < buffer.size() ? remaining + 1 : buffer.size();
        const auto count = pread(descriptor, buffer.data(), length, off_t(result.size()));
        if (count < 0 && errno == EINTR)
            continue;
        check_errno(count, "read bounded file");
        if (!count)
            return result;
        if (size_t(count) > remaining)
            throw std::invalid_argument("file exceeds its size limit");
        result.append(buffer.data(), size_t(count));
    }
}
void validate_filename(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.find('/') != name.npos ||
        name.find('\0') != name.npos)
        throw std::invalid_argument("invalid filename");
}
void write_all(int descriptor, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto count = write(descriptor, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR)
            continue;
        check_errno(count, "write file");
        if (!count)
            throw std::system_error(EIO, std::generic_category(), "write file");
        bytes.remove_prefix(size_t(count));
    }
}
void atomic_replace(int directory, const std::string &name, std::string_view bytes, uint32_t mode,
                    const std::function<void(const std::string &, int)> &verify) {
    validate_filename(name);
    if (mode & ~0777u)
        throw std::invalid_argument("invalid file permissions");
    static std::atomic<uint64_t> serial{0};
    const auto pending =
        ".pending-" + std::to_string(getpid()) + "-" + std::to_string(serial.fetch_add(1));
    const FileDescriptor output(openat(directory, pending.c_str(),
                                       O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode));
    check_errno(output.get(), "create atomic file");
    try {
        check_errno(fchmod(output.get(), mode), "atomic file permissions");
        write_all(output.get(), bytes);
        check_errno(fsync(output.get()), "atomic file flush");
        if (verify)
            verify(pending, output.get());
        check_errno(renameat(directory, pending.c_str(), directory, name.c_str()),
                    "atomic file replacement");
    } catch (...) {
        struct stat opened{}, current{};
        if (!fstat(output.get(), &opened) &&
            !fstatat(directory, pending.c_str(), &current, AT_SYMLINK_NOFOLLOW) &&
            opened.st_dev == current.st_dev && opened.st_ino == current.st_ino)
            unlinkat(directory, pending.c_str(), 0);
        throw;
    }
    check_errno(fsync(directory), "atomic directory flush");
}
void atomic_write(const std::filesystem::path &path, const std::string &contents, uint32_t mode) {
    const auto directory =
        path.parent_path().empty() ? std::filesystem::path(".") : path.parent_path();
    std::filesystem::create_directories(directory);
    const FileDescriptor parent(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    check_errno(parent.get(), "open atomic file directory");
    atomic_replace(parent.get(), path.filename().string(), contents, mode);
}
} // namespace ct
