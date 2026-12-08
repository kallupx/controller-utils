#pragma once
#include "protocol.h"
#include "interaction/trackpad_sensitivity.h"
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
    static constexpr uint32_t PointerAngleVersion = 2, Version = 3;
    uint32_t version = Version;
    char serial[20]{};
    wire::AppInput input{};
    int64_t trackpad_sensitivity_percent = DefaultTrackpadSensitivity;

    size_t size() const {
        return version == Version ? sizeof(*this) : offsetof(Packet, trackpad_sensitivity_percent);
    }

    bool read_header(size_t received) {
        if (received != size() || !memchr(serial, 0, sizeof(serial)))
            return false;
        if (version == Version)
            return valid_trackpad_sensitivity(trackpad_sensitivity_percent);
        // Versions 1 and 2 end at AppInput. Version 1 also reserved the angle field.
        if (version == 1 && input.pointer_angle_deg == 0)
            input.pointer_angle_deg = DefaultPointerAngle;
        else if (version != PointerAngleVersion)
            return false;
        trackpad_sensitivity_percent = DefaultTrackpadSensitivity;
        return true;
    }
};
} // namespace ct::optical
