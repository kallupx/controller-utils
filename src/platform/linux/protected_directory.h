#pragma once
#include "resource.h"
#include <filesystem>
#include <string>
#include <sys/stat.h>

namespace ct {
class ProtectedDirectory {
    std::filesystem::path path_;
    uid_t owner_;
    FileDescriptor directory_;
    struct stat image_{};
    FileDescriptor open_directory(struct stat &info) const;

  public:
    class Verified {
        friend class ProtectedDirectory;
        FileDescriptor directory_;
        uid_t owner_;
        Verified(FileDescriptor directory, uid_t owner)
            : directory_(std::move(directory)), owner_(owner) {}
        void verify_file(const std::string &name, const struct stat &pinned) const;

      public:
        int descriptor() const {
            return directory_.get();
        }
        FileDescriptor find_file(const std::string &name, size_t limit,
                                 mode_t *mode = nullptr) const;
        void verify_file(const std::string &name, int descriptor) const;
    };
    explicit ProtectedDirectory(std::filesystem::path path, uid_t owner = 0);
    int descriptor() const {
        return directory_.get();
    }
    Verified verified() const;
    void verify() const {
        verified();
    }
    FileDescriptor file(const std::string &name, size_t limit) const;
};
} // namespace ct
