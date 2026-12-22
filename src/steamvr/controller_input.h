#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <openvr.h>

namespace ct::steamvr {
struct GripState {
    uint64_t valid = 0, down = 0;
};

struct ControllerInput {
    struct PathRead {
        uint64_t path;
        void *buffer;
        uint32_t size, tag, required;
        int error;
        const char *name;
    };
    // Tag 33 contains a typed input value, including the driver's last update time.
    struct InputValue {
        uint64_t path, time;
        uint32_t type, visibility;
        std::array<uint8_t, 48> value;
    };
    static_assert(sizeof(PathRead) == 40 && sizeof(InputValue) == 72);
    int (*read_path)(uint64_t, PathRead *, uint32_t) = nullptr;
    uint64_t (*container)(uint32_t) = nullptr;

    ControllerInput() = default;
    ControllerInput(decltype(read_path) read, decltype(container) get_container)
        : read_path(read), container(get_container) {}

    GripState grips(vr::IVRSystem &system) const {
        GripState result;
        if (!read_path || !container)
            return result;
        const auto connected = connected_controllers(system);
        if (cached_system != &system || cached_controllers != connected) {
            cached_system = &system;
            cached_controllers = connected;
            known_types = 0;
            frame_controllers = 0;
        }
        for (auto devices = connected; devices; devices &= devices - 1) {
            const auto device = uint32_t(__builtin_ctzll(devices));
            const auto bit = uint64_t(1) << device;
            if (!(known_types & bit)) {
                char type[128]{};
                vr::ETrackedPropertyError error = vr::TrackedProp_Success;
                const auto size = system.GetStringTrackedDeviceProperty(
                    device, vr::Prop_ControllerType_String, type, sizeof(type), &error);
                if (error)
                    continue;
                known_types |= bit;
                if (size == sizeof("frame_controller") &&
                    !std::memcmp(type, "frame_controller", size))
                    frame_controllers |= bit;
            }
            if (!(frame_controllers & bit))
                continue;
            const auto root = container(device);
            InputValue value{};
            PathRead read{0, &value, sizeof(value), 0, 0, 0, "/input/grip/click"};
            if (!root || read_path(root, &read, 1) || read.error || read.tag != 33 ||
                read.required != sizeof(value) || value.type != 1 || value.visibility != 3 ||
                value.value[0] > 1) {
                known_types &= ~bit;
                frame_controllers &= ~bit;
                continue;
            }
            result.valid |= bit;
            if (value.value[0])
                result.down |= bit;
        }
        return result;
    }

  private:
    static uint64_t connected_controllers(vr::IVRSystem &system) {
        static_assert(vr::k_unMaxTrackedDeviceCount <= 64);
        std::array<vr::TrackedDeviceIndex_t, vr::k_unMaxTrackedDeviceCount> indices;
        const auto count = system.GetSortedTrackedDeviceIndicesOfClass(
            vr::TrackedDeviceClass_Controller, indices.data(), indices.size(),
            vr::k_unTrackedDeviceIndexInvalid);
        uint64_t connected = 0;
        for (uint32_t i = 0; i < count && i < indices.size(); ++i) {
            const auto device = indices[i];
            if (device < indices.size() && system.IsTrackedDeviceConnected(device))
                connected |= uint64_t(1) << device;
        }
        // Keep grip input available when the runtime has no active tracking origin.
        if (!count && !system.IsTrackedDeviceConnected(vr::k_unTrackedDeviceIndex_Hmd))
            for (uint32_t device = 0; device < indices.size(); ++device)
                if (system.IsTrackedDeviceConnected(device) &&
                    system.GetTrackedDeviceClass(device) == vr::TrackedDeviceClass_Controller)
                    connected |= uint64_t(1) << device;
        return connected;
    }

    mutable vr::IVRSystem *cached_system = nullptr;
    mutable uint64_t cached_controllers = 0, known_types = 0, frame_controllers = 0;
};
} // namespace ct::steamvr
