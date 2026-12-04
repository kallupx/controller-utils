#pragma once
#include "protocol.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstddef>
#include <cstdio>

namespace ct::optical {
// Per-user abstract sockets disappear when their providers exit.
inline socklen_t address(sockaddr_un &a, const char *channel = "optical") {
    a = {};
    a.sun_family = AF_UNIX;
    const int n = std::snprintf(a.sun_path + 1, sizeof(a.sun_path) - 1, "controller-utils.%s.v1.%u",
                                channel, unsigned(getuid()));
    return socklen_t(offsetof(sockaddr_un, sun_path) + 1 + n);
}
inline bool same_user(int fd) {
    ucred cred{};
    socklen_t size = sizeof(cred);
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) && size == sizeof(cred) &&
           cred.uid == getuid();
}
struct Packet {
    static constexpr uint32_t Version = 2;
    uint32_t version = Version;
    char serial[20]{};
    wire::AppInput input{};

    bool read_header() {
        // Version 1 reserved the angle field and required it to be zero.
        if (version == 1 && input.pointer_angle_deg == 0)
            input.pointer_angle_deg = DefaultPointerAngle;
        else if (version != Version)
            return false;
        return memchr(serial, 0, sizeof(serial));
    }
};
} // namespace ct::optical
