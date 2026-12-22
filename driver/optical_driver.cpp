#include "publish_input.h"
#include "steamvr/optical_socket.h"
#include "platform/linux/resource.h"
#include <memory>
#include <cerrno>
#include <ctime>

namespace {
double now() {
    timespec t{};
    return clock_gettime(CLOCK_MONOTONIC_RAW, &t) == 0 ? t.tv_sec + t.tv_nsec * 1e-9 : 0;
}
class Provider final : public vr::IServerTrackedDeviceProvider {
    ct::FileDescriptor listener, peer;
    std::unique_ptr<ct::TrackedInput> tracked;
    ct::optical::Packet current;
    double next_accept = 0;
    bool pending = false;
    void release() {
        if (tracked)
            tracked->yield();
        peer.reset();
        current = {};
        next_accept = 0;
        pending = false;
    }
    bool flush(double t) {
        if (!pending)
            return true;
        try {
            if (!tracked->register_device(current.serial)) {
                release();
                return false;
            }
        } catch (const std::exception &) {
            release();
            return false;
        }
        const bool fresh = (current.input.flags & 3u) == 3u &&
                           ct::wire::fresh_input_time(current.input.time, t) &&
                           ct::wire::fresh_input_time(current.input.pose_time, t);
        if (!fresh) {
            tracked->yield();
            pending = false;
        } else if (tracked->device_index() != vr::k_unTrackedDeviceIndexInvalid) {
            pending = false;
            ct::publish_input(*tracked, current.input, t, current.trackpad_sensitivity_percent);
        }
        return true;
    }

  public:
    vr::EVRInitError Init(vr::IVRDriverContext *context) override {
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        try {
            tracked = std::make_unique<ct::TrackedInput>(
                vr::VRServerDriverHost(), vr::VRDriverInput(), vr::VRPropertiesRaw());
            listener.reset(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
            sockaddr_un addr{};
            const auto size = ct::optical::address(addr);
            if (!listener || bind(listener.get(), reinterpret_cast<sockaddr *>(&addr), size) ||
                listen(listener.get(), 1))
                throw std::runtime_error("Cannot open the Controller Utils optical socket");
        } catch (const std::exception &e) {
            vr::VRDriverLog()->Log(e.what());
            Cleanup();
            return vr::VRInitError_Driver_Failed;
        }
        return vr::VRInitError_None;
    }
    void Cleanup() override {
        release();
        listener.reset();
        tracked.reset();
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }
    const char *const *GetInterfaceVersions() override {
        return vr::k_InterfaceVersions;
    }
    void RunFrame() override {
        if (!listener)
            return;
        const auto t = now();
        if (!peer) {
            if (t < next_accept)
                return;
            next_accept = t + .05;
            peer.reset(accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!peer)
                return;
            if (!ct::optical::same_user(peer.get())) {
                release();
                return;
            }
        }
        for (int i = 0; i < 32; ++i) {
            ct::optical::Packet p{};
            const auto n = recv(peer.get(), &p, sizeof(p), MSG_TRUNC | MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (n < 0 || !p.read_header(size_t(n))) {
                release();
                return;
            }
            const auto last = current.input.time;
            if (!std::isfinite(p.input.session_start) || p.input.session_start <= 0 ||
                !ct::wire::app_input(p.input, t, last,
                                     last ? current.input.session_start : p.input.session_start))
                continue;
            if (!std::memchr(p.serial, '\0', sizeof(p.serial))) {
                release();
                return;
            }
            if (last && std::strcmp(p.serial, current.serial) != 0) {
                release();
                return;
            }
            if (pending && ct::input_transition(current.input, p.input, t) && !flush(t))
                return;
            current = p;
            pending = true;
        }
        if (!flush(t))
            return;
        if ((current.input.flags & 3u) != 3u ||
            !ct::wire::fresh_input_time(current.input.time, t) ||
            !ct::wire::fresh_input_time(current.input.pose_time, t))
            tracked->yield();
    }
    bool ShouldBlockStandbyMode() override {
        return false;
    }
    void EnterStandby() override {
        release();
    }
    void LeaveStandby() override {}
};
Provider provider;
} // namespace
extern "C" __attribute__((visibility("default"))) void *HmdDriverFactory(const char *name,
                                                                         int *code) {
    if (name && !strcmp(name, vr::IServerTrackedDeviceProvider_Version))
        return &provider;
    if (code)
        *code = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
