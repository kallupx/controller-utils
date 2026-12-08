#include "fake_openvr.h"
#include <ivrmailbox_001.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <array>
#include <cassert>
#include <unistd.h>
#include <openvr.h>

namespace {
ct_test::State state;
ct_test::System system_token{state};
ct_test::Applications applications_token{state};
ct_test::Overlay overlay_token{state};
struct Settings final : vr::IVRSettings {
    const char *GetSettingsErrorNameFromEnum(vr::EVRSettingsError) override {
        return "error";
    }
    bool GetBool(const char *section, const char *key, vr::EVRSettingsError *error) override {
        assert(std::strcmp(section, "camera") == 0 &&
               std::strcmp(key, "enableConstructRoomView") == 0);
        *error = state.no_home_camera_setting  ? vr::VRSettingsError_UnsetSettingHasNoDefault
                 : state.camera_setting_denied ? vr::VRSettingsError_AccessDenied
                                               : vr::VRSettingsError_None;
        return state.home_passthrough;
    }
    void SetBool(const char *, const char *, bool, vr::EVRSettingsError *) override {}
    void SetInt32(const char *, const char *, int32_t, vr::EVRSettingsError *) override {}
    void SetFloat(const char *, const char *, float, vr::EVRSettingsError *) override {}
    void SetString(const char *, const char *, const char *, vr::EVRSettingsError *) override {}
    int32_t GetInt32(const char *, const char *, vr::EVRSettingsError *) override {
        return 0;
    }
    float GetFloat(const char *, const char *, vr::EVRSettingsError *) override {
        return 0;
    }
    void GetString(const char *, const char *, char *, uint32_t, vr::EVRSettingsError *) override {}
    void RemoveSection(const char *, vr::EVRSettingsError *) override {}
    void RemoveKeyInSection(const char *, const char *, vr::EVRSettingsError *) override {}
} settings_token;
struct Chaperone final : vr::IVRChaperone {
    vr::ChaperoneCalibrationState GetCalibrationState() override {
        return vr::ChaperoneCalibrationState_OK;
    }
    bool GetPlayAreaSize(float *, float *) override {
        return false;
    }
    bool GetPlayAreaRect(vr::HmdQuad_t *) override {
        return false;
    }
    void ReloadInfo() override {}
    void SetSceneColor(vr::HmdColor_t) override {}
    void GetBoundsColor(vr::HmdColor_t *, int, float, vr::HmdColor_t *) override {}
    bool AreBoundsVisible() override {
        return false;
    }
    void ForceBoundsVisible(bool) override {}
    void ResetZeroPose(vr::ETrackingUniverseOrigin origin) override {
        assert(origin == (state.zero_pose_resets % 2 ? vr::TrackingUniverseStanding
                                                     : vr::TrackingUniverseSeated));
        ++state.zero_pose_resets;
    }
} chaperone;
struct Mailbox final : vr::IVRMailbox {
    vr::vrmb_typeb undoc1(const char *name, vr::vrmb_typea *handle) override {
        assert(!state.mailbox_open && std::strncmp(name, "controllerutils.", 16) == 0);
        state.mailbox_open = true;
        *handle = 42;
        return vr::valuea;
    }
    vr::vrmb_typeb undoc2(vr::vrmb_typea handle) override {
        assert(state.mailbox_open && handle == 42);
        state.mailbox_open = false;
        return vr::valuea;
    }
    vr::vrmb_typeb undoc3(vr::vrmb_typea handle, const char *destination,
                          const char *message) override {
        assert(state.mailbox_open && handle == 42);
        if (state.mailbox_send_failure)
            return vr::vrmb_typeb(1);
        assert(!std::strcmp(destination, "vrcompositor_systemlayer"));
        if (!std::strcmp(message, R"({"type":"camera_room_view_toggle"})")) {
            state.scene_passthrough = !state.scene_passthrough;
        } else {
            if (!std::strcmp(message, R"({"type":"set_camera_roomview_enabled","enabled":true})"))
                state.home_passthrough = true;
            else {
                assert(!std::strcmp(message,
                                    R"({"type":"set_camera_roomview_enabled","enabled":false})"));
                state.home_passthrough = false;
            }
        }
        return vr::valuea;
    }
    vr::vrmb_typeb undoc4(vr::vrmb_typea, char *, uint32_t, uint32_t *) override {
        return vr::vrmb_typeb(1);
    }
} mailbox;
} // namespace
extern "C" uint32_t VR_InitInternal(vr::EVRInitError *error, vr::EVRApplicationType application) {
    ++state.initialized;
    state.application_type = unsigned(application);
    *error = state.init_failure ? vr::EVRInitError(100) : vr::VRInitError_None;
    return 1;
}
extern "C" void VR_ShutdownInternal() {
    ++state.shutdown;
}
extern "C" void *VR_GetGenericInterface(const char *name, vr::EVRInitError *error) {
    if (state.interface_failure) {
        *error = vr::EVRInitError(105);
        return nullptr;
    }
    *error = vr::VRInitError_None;
    if (!std::strcmp(name, "IVRSystem_026"))
        return &system_token;
    if (!std::strcmp(name, "IVROverlay_028"))
        return &overlay_token;
    if (!std::strcmp(name, "IVRApplications_008"))
        return &applications_token;
    if (!std::strcmp(name, vr::IVRSettings_Version))
        return &settings_token;
    if (!std::strcmp(name, "IVRMailbox_001"))
        return &mailbox;
    if (!std::strcmp(name, vr::IVRChaperone_Version))
        return &chaperone;
    *error = vr::EVRInitError(105);
    return nullptr;
}
extern "C" ct_test::State *ct_test_state() {
    return &state;
}
