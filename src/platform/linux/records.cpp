#include "records.h"
#include "error.h"
#include "files.h"

namespace ct {
std::optional<std::string> read_record(const ProtectedDirectory &directory, const std::string &name,
                                       size_t limit, mode_t *mode) {
    const auto store = directory.verified();
    const auto file = store.find_file(name, limit, mode);
    if (!file)
        return std::nullopt;
    auto bytes = read_file(file.get(), limit);
    store.verify_file(name, file.get());
    return bytes;
}
void write_record(const ProtectedDirectory &directory, const std::string &name,
                  const std::string &bytes, uint32_t mode) {
    if (bytes.size() > MaxRecordSize || (mode & ~0777u) || !(mode & 0400) || (mode & 0022))
        throw std::invalid_argument("Invalid protected record size or permissions");
    const auto store = directory.verified();
    store.find_file(name, MaxRecordSize);
    atomic_replace(store.descriptor(), name, bytes, mode,
                   [&](const std::string &pending, int fd) { store.verify_file(pending, fd); });
}
void erase_record(const ProtectedDirectory &directory, const std::string &name) {
    const auto store = directory.verified();
    const auto file = store.find_file(name, MaxRecordSize);
    if (!file)
        return;
    check_errno(unlinkat(store.descriptor(), name.c_str(), 0), "remove protected record");
    check_errno(fsync(store.descriptor()), "flush removed protected record");
}
} // namespace ct
