#include "fake_openvr.h"
#include <ivrmailbox_001.h>
#include <utility>

namespace {
using namespace vr;
#define VR_STUB(result, name, ...)                                                                 \
    result name(__VA_ARGS__) override {                                                            \
        return {};                                                                                 \
    }
ct_test::State state;
ct_test::System system_token{state};
ct_test::Applications applications_token{state};
ct_test::Overlay overlay_token{state};
struct Settings final : IVRSettings {
    const char *GetSettingsErrorNameFromEnum(EVRSettingsError) override {
        return "error";
    }
    bool GetBool(const char *section, const char *key, EVRSettingsError *error) override {
        assert(std::strcmp(section, "camera") == 0 &&
               std::strcmp(key, "enableConstructRoomView") == 0);
        *error = state.no_home_camera_setting  ? VRSettingsError_UnsetSettingHasNoDefault
                 : state.camera_setting_denied ? VRSettingsError_AccessDenied
                                               : VRSettingsError_None;
        return state.home_passthrough;
    }
    void SetBool(const char *, const char *, bool, EVRSettingsError *) override {}
    void SetInt32(const char *, const char *, int32_t, EVRSettingsError *) override {}
    void SetFloat(const char *, const char *, float, EVRSettingsError *) override {}
    void SetString(const char *, const char *, const char *, EVRSettingsError *) override {}
    VR_STUB(int32_t, GetInt32, const char *, const char *, EVRSettingsError *)
    VR_STUB(float, GetFloat, const char *, const char *, EVRSettingsError *)
    void GetString(const char *, const char *, char *, uint32_t, EVRSettingsError *) override {}
    void RemoveSection(const char *, EVRSettingsError *) override {}
    void RemoveKeyInSection(const char *, const char *, EVRSettingsError *) override {}
} settings_token;
struct Chaperone final : IVRChaperone {
    ChaperoneCalibrationState GetCalibrationState() override {
        return ChaperoneCalibrationState_OK;
    }
    VR_STUB(bool, GetPlayAreaSize, float *, float *)
    VR_STUB(bool, GetPlayAreaRect, HmdQuad_t *)
    void ReloadInfo() override {}
    void SetSceneColor(HmdColor_t) override {}
    void GetBoundsColor(HmdColor_t *, int, float, HmdColor_t *) override {}
    VR_STUB(bool, AreBoundsVisible)
    void ForceBoundsVisible(bool) override {}
    void ResetZeroPose(ETrackingUniverseOrigin origin) override {
        assert(origin ==
               (state.zero_pose_resets % 2 ? TrackingUniverseStanding : TrackingUniverseSeated));
        ++state.zero_pose_resets;
    }
} chaperone;
struct Mailbox final : IVRMailbox {
    vrmb_typeb undoc1(const char *name, vrmb_typea *handle) override {
        assert(!state.mailbox_open && std::strncmp(name, "controllerutils.", 16) == 0);
        state.mailbox_open = true;
        *handle = 42;
        return valuea;
    }
    vrmb_typeb undoc2(vrmb_typea handle) override {
        assert(state.mailbox_open && handle == 42);
        state.mailbox_open = false;
        return valuea;
    }
    vrmb_typeb undoc3(vrmb_typea handle, const char *destination, const char *message) override {
        assert(state.mailbox_open && handle == 42);
        if (state.mailbox_send_failure)
            return vrmb_typeb(1);
        assert(!std::strcmp(destination, "vrcompositor_systemlayer"));
        if (!std::strcmp(message, R"({"type":"camera_room_view_toggle"})"))
            state.scene_passthrough = !state.scene_passthrough;
        else {
            const bool enabled =
                !std::strcmp(message, R"({"type":"set_camera_roomview_enabled","enabled":true})");
            assert(
                enabled ||
                !std::strcmp(message, R"({"type":"set_camera_roomview_enabled","enabled":false})"));
            state.home_passthrough = enabled;
        }
        return valuea;
    }
    vrmb_typeb undoc4(vrmb_typea, char *, uint32_t, uint32_t *) override {
        return vrmb_typeb(1);
    }
} mailbox;
} // namespace
extern "C" uint32_t VR_InitInternal(EVRInitError *error, EVRApplicationType application) {
    ++state.initialized;
    state.application_type = unsigned(application);
    *error = state.init_failure ? EVRInitError(100) : VRInitError_None;
    return 1;
}
extern "C" void VR_ShutdownInternal() {
    ++state.shutdown;
}
extern "C" void *VR_GetGenericInterface(const char *name, EVRInitError *error) {
    if (state.interface_failure) {
        *error = EVRInitError(105);
        return nullptr;
    }
    *error = VRInitError_None;
    const std::pair<const char *, void *> interfaces[] = {
        {"IVRSystem_026", &system_token},
        {"IVROverlay_028", &overlay_token},
        {"IVRApplications_008", &applications_token},
        {IVRSettings_Version, &settings_token},
        {"IVRMailbox_001", &mailbox},
        {IVRChaperone_Version, &chaperone},
    };
    for (const auto &[version, instance] : interfaces)
        if (!std::strcmp(name, version))
            return instance;
    *error = EVRInitError(105);
    return nullptr;
}
extern "C" ct_test::State *ct_test_state() {
    return &state;
}
