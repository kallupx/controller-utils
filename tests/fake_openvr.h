#pragma once
#include <openvr.h>
#include <array>
#include <atomic>
#include <cassert>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <stdexcept>
#include <unistd.h>

namespace ct_test {
using namespace vr;

struct State {
    const char *keyboard_target = nullptr;
    bool head_valid = false, identify_failure = false, startup_failure = false, scene = false,
         overlay_failure = false, keyboard_failure = false, no_home_camera_setting = false,
         camera_setting_denied = false, mailbox_send_failure = false, init_failure = false,
         interface_failure = false;
    bool startup_enabled = false, home_passthrough = false, scene_passthrough = false,
         mailbox_open = false;
    unsigned initialized = 0, shutdown = 0, application_type = 0, zero_pose_resets = 0;
    std::atomic<unsigned> identified{0}, startup_calls{0}, pose_calls{0}, next_overlay{0},
        overlays_created{0}, overlays_destroyed{0}, textures_submitted{0}, overlays_shown{0},
        keyboard_shown{0}, keyboard_positioned{0};
    std::array<float, 512> overlay_widths{};

    void reset() {
        assert(!mailbox_open);
        keyboard_target = nullptr;
        head_valid = identify_failure = startup_failure = scene = overlay_failure =
            keyboard_failure = no_home_camera_setting = camera_setting_denied =
                mailbox_send_failure = init_failure = interface_failure = false;
        startup_enabled = home_passthrough = scene_passthrough = false;
        initialized = shutdown = application_type = zero_pose_resets = 0;
        identified = startup_calls = pose_calls = next_overlay = overlays_created =
            overlays_destroyed = textures_submitted = overlays_shown = keyboard_shown =
                keyboard_positioned = 0;
        overlay_widths.fill(0);
    }
};
inline State local_state;

class Library {
    void *handle;

  public:
    const std::filesystem::path path =
        std::filesystem::read_symlink("/proc/self/exe").parent_path() / "fake_openvr.so";
    using StateGetter = State *(*)();
    StateGetter get;

    Library() : handle(nullptr), get(nullptr) {
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle)
            throw std::runtime_error(dlerror());
        get = reinterpret_cast<StateGetter>(dlsym(handle, "ct_test_state"));
        if (!get) {
            dlclose(handle);
            throw std::runtime_error("Missing ct_test_state");
        }
    }
    Library(const Library &) = delete;
    ~Library() {
        const int result = dlclose(handle);
        assert(result == 0);
        (void)result;
    }
    State &state() const {
        return *get();
    }
};

#define VR_STUB(result, name, ...)                                                                 \
    result name(__VA_ARGS__) override {                                                            \
        return {};                                                                                 \
    }

#define DEVICE_PROPERTY(name, type)                                                                \
    VR_STUB(type, Get##name##TrackedDeviceProperty, TrackedDeviceIndex_t, ETrackedDeviceProperty,  \
            ETrackedPropertyError *)

struct System : IVRSystem {
    State &state;
    explicit System(State &state = local_state) : state(state) {}
    void GetRecommendedRenderTargetSize(uint32_t *, uint32_t *) override {}
    VR_STUB(HmdMatrix44_t, GetProjectionMatrix, EVREye, float, float)
    void GetProjectionRaw(EVREye, float *, float *, float *, float *) override {}
    VR_STUB(bool, ComputeDistortion, EVREye, float, float, DistortionCoordinates_t *)
    VR_STUB(bool, ComputeDistortionSet, EVREye, EVRDistortionChannel, bool, uint32_t,
            const DistortionCoordinate_t *, DistortionCoordinate_t *)
    HmdMatrix34_t GetEyeToHeadTransform(EVREye eye) override {
        auto pose = System::GetRawZeroPoseToStandingAbsoluteTrackingPose();
        pose.m[0][3] = eye == Eye_Left ? -.0325f : .0325f;
        return pose;
    }
    VR_STUB(bool, GetTimeSinceLastVsync, float *, uint64_t *)
    VR_STUB(int32_t, GetD3D9AdapterIndex)
    void GetDXGIOutputInfo(int32_t *) override {}
    void GetOutputDevice(uint64_t *, ETextureType, VkInstance_T *) override {}
    VR_STUB(bool, IsDisplayOnDesktop)
    VR_STUB(bool, SetDisplayVisibility, bool)
    void GetDeviceToAbsoluteTrackingPose(ETrackingUniverseOrigin, float, TrackedDevicePose_t *poses,
                                         uint32_t count) override {
        ++state.pose_calls;
        std::memset(poses, 0, sizeof(*poses) * count);
        if (state.head_valid && count) {
            poses[0].bDeviceIsConnected = poses[0].bPoseIsValid = true;
            poses[0].eTrackingResult = TrackingResult_Running_OK;
            poses[0].mDeviceToAbsoluteTracking =
                System::GetRawZeroPoseToStandingAbsoluteTrackingPose();
        }
    }
    VR_STUB(HmdMatrix34_t, GetSeatedZeroPoseToStandingAbsoluteTrackingPose)
    HmdMatrix34_t GetRawZeroPoseToStandingAbsoluteTrackingPose() override {
        return {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
    }
    VR_STUB(uint32_t, GetSortedTrackedDeviceIndicesOfClass, ETrackedDeviceClass,
            TrackedDeviceIndex_t *, uint32_t, TrackedDeviceIndex_t)
    VR_STUB(EDeviceActivityLevel, GetTrackedDeviceActivityLevel, TrackedDeviceIndex_t)
    void ApplyTransform(TrackedDevicePose_t *, const TrackedDevicePose_t *,
                        const HmdMatrix34_t *) override {}
    VR_STUB(TrackedDeviceIndex_t, GetTrackedDeviceIndexForControllerRole, ETrackedControllerRole)
    VR_STUB(ETrackedControllerRole, GetControllerRoleForTrackedDeviceIndex, TrackedDeviceIndex_t)
    VR_STUB(ETrackedDeviceClass, GetTrackedDeviceClass, TrackedDeviceIndex_t)
    VR_STUB(bool, IsTrackedDeviceConnected, TrackedDeviceIndex_t)
    DEVICE_PROPERTY(Bool, bool)
    DEVICE_PROPERTY(Float, float)
    DEVICE_PROPERTY(Int32, int32_t)
    DEVICE_PROPERTY(Uint64, uint64_t)
    DEVICE_PROPERTY(Matrix34, HmdMatrix34_t)
    VR_STUB(uint32_t, GetArrayTrackedDeviceProperty, TrackedDeviceIndex_t, ETrackedDeviceProperty,
            PropertyTypeTag_t, void *, uint32_t, ETrackedPropertyError *)
    VR_STUB(uint32_t, GetStringTrackedDeviceProperty, TrackedDeviceIndex_t, ETrackedDeviceProperty,
            char *, uint32_t, ETrackedPropertyError *)
    VR_STUB(const char *, GetPropErrorNameFromEnum, ETrackedPropertyError)
    VR_STUB(bool, PollNextEvent, VREvent_t *, uint32_t)
    VR_STUB(bool, PollNextEventWithPose, ETrackingUniverseOrigin, VREvent_t *, uint32_t,
            TrackedDevicePose_t *)
    VR_STUB(bool, PollNextEventWithPoseAndOverlays, ETrackingUniverseOrigin, VREvent_t *, uint32_t,
            TrackedDevicePose_t *, VROverlayHandle_t *)
    VR_STUB(const char *, GetEventTypeNameFromEnum, EVREventType)
    VR_STUB(HiddenAreaMesh_t, GetHiddenAreaMesh, EVREye, EHiddenAreaMeshType)
    VR_STUB(bool, GetEyeTrackedFoveationCenter, HmdVector2_t *, HmdVector2_t *)
    VR_STUB(bool, GetEyeTrackedFoveationCenterForProjection, const HmdMatrix44_t *, HmdVector2_t *)
    VR_STUB(bool, GetControllerState, TrackedDeviceIndex_t, VRControllerState_t *, uint32_t)
    VR_STUB(bool, GetControllerStateWithPose, ETrackingUniverseOrigin, TrackedDeviceIndex_t,
            VRControllerState_t *, uint32_t, TrackedDevicePose_t *)
    void TriggerHapticPulse(TrackedDeviceIndex_t, uint32_t, unsigned short) override {}
    VR_STUB(const char *, GetButtonIdNameFromEnum, EVRButtonId)
    VR_STUB(const char *, GetControllerAxisTypeNameFromEnum, EVRControllerAxisType)
    VR_STUB(bool, IsInputAvailable)
    VR_STUB(bool, IsSteamVRDrawingControllers)
    VR_STUB(bool, ShouldApplicationPause)
    VR_STUB(bool, ShouldApplicationReduceRenderingWork)
    VR_STUB(EVRFirmwareError, PerformFirmwareUpdate, TrackedDeviceIndex_t)
    void AcknowledgeQuit_Exiting() override {}
    VR_STUB(uint32_t, GetAppContainerFilePaths, char *, uint32_t)
    VR_STUB(const char *, GetRuntimeVersion)
    VR_STUB(EVRInitError, SetSDKVersion, uint32_t, uint32_t, uint32_t)
};
#undef DEVICE_PROPERTY

#define APP_STUB(...) VR_STUB(EVRApplicationError, __VA_ARGS__)

struct Applications : IVRApplications {
    State &state;
    explicit Applications(State &state = local_state) : state(state) {}
    APP_STUB(AddApplicationManifest, const char *, bool)
    APP_STUB(RemoveApplicationManifest, const char *)
    VR_STUB(bool, IsApplicationInstalled, const char *)
    VR_STUB(uint32_t, GetApplicationCount)
    APP_STUB(GetApplicationKeyByIndex, uint32_t, char *, uint32_t)
    APP_STUB(GetApplicationKeyByProcessId, uint32_t, char *, uint32_t)
    APP_STUB(LaunchApplication, const char *)
    APP_STUB(LaunchTemplateApplication, const char *, const char *, const AppOverrideKeys_t *,
             uint32_t)
    APP_STUB(LaunchApplicationFromMimeType, const char *, const char *)
    APP_STUB(LaunchDashboardOverlay, const char *)
    VR_STUB(bool, CancelApplicationLaunch, const char *)
    EVRApplicationError IdentifyApplication(uint32_t unProcessId, const char *pchAppKey) override {
        if (unProcessId != uint32_t(getpid()) ||
            std::strcmp(pchAppKey, "org.controllerutils.frame") || state.identify_failure)
            return VRApplicationError_UnknownApplication;
        ++state.identified;
        return VRApplicationError_None;
    }
    VR_STUB(uint32_t, GetApplicationProcessId, const char *)
    VR_STUB(const char *, GetApplicationsErrorNameFromEnum, EVRApplicationError)
    VR_STUB(uint32_t, GetApplicationPropertyString, const char *, EVRApplicationProperty, char *,
            uint32_t, EVRApplicationError *)
    VR_STUB(bool, GetApplicationPropertyBool, const char *, EVRApplicationProperty,
            EVRApplicationError *)
    VR_STUB(uint64_t, GetApplicationPropertyUint64, const char *, EVRApplicationProperty,
            EVRApplicationError *)
    EVRApplicationError SetApplicationAutoLaunch(const char *, bool enabled) override {
        ++state.startup_calls;
        if (state.startup_failure)
            return VRApplicationError_UnknownApplication;
        state.startup_enabled = enabled;
        return VRApplicationError_None;
    }
    bool GetApplicationAutoLaunch(const char *) override {
        return state.startup_enabled;
    }
    APP_STUB(SetDefaultApplicationForMimeType, const char *, const char *)
    VR_STUB(bool, GetDefaultApplicationForMimeType, const char *, char *, uint32_t)
    VR_STUB(bool, GetApplicationSupportedMimeTypes, const char *, char *, uint32_t)
    VR_STUB(uint32_t, GetApplicationsThatSupportMimeType, const char *, char *, uint32_t)
    VR_STUB(uint32_t, GetApplicationLaunchArguments, uint32_t, char *, uint32_t)
    APP_STUB(GetStartingApplication, char *, uint32_t)
    VR_STUB(EVRSceneApplicationState, GetSceneApplicationState)
    APP_STUB(PerformApplicationPrelaunchCheck, const char *)
    VR_STUB(const char *, GetSceneApplicationStateNameFromEnum, EVRSceneApplicationState)
    APP_STUB(LaunchInternalProcess, const char *, const char *, const char *)
    APP_STUB(RegisterSubprocess, uint32_t)
    uint32_t GetCurrentSceneProcessId() override {
        return state.scene ? 42 : 0;
    }
};
#undef APP_STUB

#define OVERLAY_STUB(name, ...) VR_STUB(EVROverlayError, name, VROverlayHandle_t, __VA_ARGS__)
#define OVERLAY_PROPERTY(name, type)                                                               \
    OVERLAY_STUB(SetOverlay##name, type)                                                           \
    OVERLAY_STUB(GetOverlay##name, type *)

struct Overlay : IVROverlay {
    State &state;
    explicit Overlay(State &state = local_state) : state(state) {}
    EVROverlayError FindOverlay(const char *pchOverlayKey,
                                VROverlayHandle_t *pOverlayHandle) override {
        const auto target = state.keyboard_target;
        if (target && !std::strcmp(target, pchOverlayKey)) {
            *pOverlayHandle = 42;
            return VROverlayError_None;
        }
        return VROverlayError_UnknownOverlay;
    }
    EVROverlayError CreateOverlay(const char *, const char *,
                                  VROverlayHandle_t *pOverlayHandle) override {
        if (state.overlay_failure)
            return VROverlayError_RequestFailed;
        *pOverlayHandle = ++state.next_overlay;
        ++state.overlays_created;
        return VROverlayError_None;
    }
    OVERLAY_STUB(CreateSubviewOverlay, const char *, const char *, VROverlayHandle_t *)
    EVROverlayError DestroyOverlay(VROverlayHandle_t) override {
        ++state.overlays_destroyed;
        return VROverlayError_None;
    }
    VR_STUB(uint32_t, GetOverlayKey, VROverlayHandle_t, char *, uint32_t, EVROverlayError *)
    VR_STUB(uint32_t, GetOverlayName, VROverlayHandle_t, char *, uint32_t, EVROverlayError *)
    OVERLAY_STUB(SetOverlayName, const char *)
    OVERLAY_STUB(GetOverlayImageData, void *, uint32_t, uint32_t *, uint32_t *)
    VR_STUB(const char *, GetOverlayErrorNameFromEnum, EVROverlayError)
    OVERLAY_STUB(SetOverlayRenderingPid, uint32_t)
    VR_STUB(uint32_t, GetOverlayRenderingPid, VROverlayHandle_t)
    OVERLAY_STUB(SetOverlayFlag, VROverlayFlags, bool)
    OVERLAY_STUB(GetOverlayFlag, VROverlayFlags, bool *)
    OVERLAY_STUB(GetOverlayFlags, uint32_t *)
    OVERLAY_STUB(SetOverlayColor, float, float, float)
    OVERLAY_STUB(GetOverlayColor, float *, float *, float *)
    OVERLAY_PROPERTY(Alpha, float)
    OVERLAY_PROPERTY(TexelAspect, float)
    OVERLAY_PROPERTY(SortOrder, uint32_t)
    EVROverlayError SetOverlayWidthInMeters(VROverlayHandle_t ulOverlayHandle,
                                            float fWidthInMeters) override {
        state.overlay_widths.at(ulOverlayHandle) = fWidthInMeters;
        return VROverlayError_None;
    }
    OVERLAY_STUB(GetOverlayWidthInMeters, float *)
    OVERLAY_PROPERTY(Curvature, float)
    OVERLAY_PROPERTY(PreCurvePitch, float)
    OVERLAY_PROPERTY(TextureColorSpace, EColorSpace)
    OVERLAY_STUB(SetOverlayTextureBounds, const VRTextureBounds_t *)
    OVERLAY_STUB(GetOverlayTextureBounds, VRTextureBounds_t *)
    OVERLAY_STUB(GetOverlayTransformType, VROverlayTransformType *)
    OVERLAY_STUB(SetOverlayTransformAbsolute, ETrackingUniverseOrigin, const HmdMatrix34_t *)
    OVERLAY_STUB(GetOverlayTransformAbsolute, ETrackingUniverseOrigin *, HmdMatrix34_t *)
    OVERLAY_STUB(SetOverlayTransformTrackedDeviceRelative, TrackedDeviceIndex_t,
                 const HmdMatrix34_t *)
    OVERLAY_STUB(GetOverlayTransformTrackedDeviceRelative, TrackedDeviceIndex_t *, HmdMatrix34_t *)
    OVERLAY_STUB(SetOverlayTransformTrackedDeviceComponent, TrackedDeviceIndex_t, const char *)
    OVERLAY_STUB(GetOverlayTransformTrackedDeviceComponent, TrackedDeviceIndex_t *, char *,
                 uint32_t)
    OVERLAY_STUB(SetOverlayTransformCursor, const HmdVector2_t *)
    OVERLAY_STUB(GetOverlayTransformCursor, HmdVector2_t *)
    OVERLAY_STUB(SetOverlayTransformProjection, ETrackingUniverseOrigin, const HmdMatrix34_t *,
                 const VROverlayProjection_t *, vr::EVREye)
    OVERLAY_STUB(SetSubviewPosition, float, float)
    EVROverlayError ShowOverlay(VROverlayHandle_t) override {
        ++state.overlays_shown;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, HideOverlay, VROverlayHandle_t)
    VR_STUB(bool, IsOverlayVisible, VROverlayHandle_t)
    EVROverlayError GetTransformForOverlayCoordinates(VROverlayHandle_t overlay,
                                                      ETrackingUniverseOrigin, HmdVector2_t point,
                                                      HmdMatrix34_t *out) override {
        *out = {
            {{1, 0, 0, 0}, {0, 1, 0, point.v[1] * state.overlay_widths.at(overlay)}, {0, 0, 1, 0}}};
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, WaitFrameSync, uint32_t)
    VR_STUB(bool, PollNextOverlayEvent, VROverlayHandle_t, VREvent_t *, uint32_t)
    OVERLAY_PROPERTY(InputMethod, VROverlayInputMethod)
    OVERLAY_STUB(GetOverlayMouseScale, HmdVector2_t *)
    OVERLAY_STUB(SetOverlayMouseScale, const HmdVector2_t *)
    VR_STUB(bool, ComputeOverlayIntersection, VROverlayHandle_t,
            const VROverlayIntersectionParams_t *, VROverlayIntersectionResults_t *)
    VR_STUB(bool, IsHoverTargetOverlay, VROverlayHandle_t)
    OVERLAY_STUB(SetOverlayIntersectionMask, VROverlayIntersectionMaskPrimitive_t *, uint32_t,
                 uint32_t)
    OVERLAY_STUB(TriggerLaserMouseHapticVibration, float, float, float)
    OVERLAY_STUB(SetOverlayCursor, VROverlayHandle_t)
    OVERLAY_STUB(SetOverlayCursorPositionOverride, const HmdVector2_t *)
    VR_STUB(EVROverlayError, ClearOverlayCursorPositionOverride, VROverlayHandle_t)
    EVROverlayError SetOverlayTexture(VROverlayHandle_t, const Texture_t *) override {
        ++state.textures_submitted;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, ClearOverlayTexture, VROverlayHandle_t)
    OVERLAY_STUB(SetOverlayRaw, void *, uint32_t, uint32_t, uint32_t)
    OVERLAY_STUB(SetOverlayFromFile, const char *)
    OVERLAY_STUB(GetOverlayTexture, void **, void *, uint32_t *, uint32_t *, uint32_t *,
                 ETextureType *, EColorSpace *, VRTextureBounds_t *)
    OVERLAY_STUB(ReleaseNativeOverlayHandle, void *)
    EVROverlayError GetOverlayTextureSize(VROverlayHandle_t, uint32_t *pWidth,
                                          uint32_t *pHeight) override {
        *pWidth = *pHeight = 128;
        return VROverlayError_None;
    }
    EVROverlayError CreateDashboardOverlay(const char *, const char *,
                                           VROverlayHandle_t *pMainHandle,
                                           VROverlayHandle_t *pThumbnailHandle) override {
        *pMainHandle = ++state.next_overlay;
        *pThumbnailHandle = ++state.next_overlay;
        state.overlays_created += 2;
        return VROverlayError_None;
    }
    VR_STUB(bool, IsDashboardVisible)
    VR_STUB(bool, IsActiveDashboardOverlay, VROverlayHandle_t)
    OVERLAY_STUB(SetDashboardOverlaySceneProcess, uint32_t)
    OVERLAY_STUB(GetDashboardOverlaySceneProcess, uint32_t *)
    void ShowDashboard(const char *) override {}
    VR_STUB(vr::TrackedDeviceIndex_t, GetPrimaryDashboardDevice)
    VR_STUB(EVROverlayError, ShowKeyboard, EGamepadTextInputMode, EGamepadTextInputLineMode,
            uint32_t, const char *, uint32_t, const char *, uint64_t)
    EVROverlayError ShowKeyboardForOverlay(VROverlayHandle_t ulOverlayHandle,
                                           EGamepadTextInputMode eInputMode,
                                           EGamepadTextInputLineMode eLineInputMode,
                                           uint32_t unFlags, const char *pchDescription,
                                           uint32_t unCharMax, const char *pchExistingText,
                                           uint64_t uUserValue) override {
        if (ulOverlayHandle != 42 || eInputMode != k_EGamepadTextInputModeNormal ||
            eLineInputMode != k_EGamepadTextInputLineModeSingleLine ||
            unFlags !=
                (KeyboardFlag_Minimal | KeyboardFlag_HideDoneKey | KeyboardFlag_ShowArrowKeys) ||
            *pchDescription || unCharMax != 1024 || *pchExistingText || uUserValue)
            return VROverlayError_InvalidParameter;
        ++state.keyboard_shown;
        return state.keyboard_failure ? VROverlayError_RequestFailed : VROverlayError_None;
    }
    VR_STUB(uint32_t, GetKeyboardText, char *, uint32_t)
    void HideKeyboard() override {}
    void SetKeyboardTransformAbsolute(ETrackingUniverseOrigin, const HmdMatrix34_t *) override {}
    void SetKeyboardPositionForOverlay(VROverlayHandle_t ulOverlayHandle,
                                       HmdRect2_t avoidRect) override {
        if (ulOverlayHandle == 42 && avoidRect.vTopLeft.v[0] == 0 && avoidRect.vTopLeft.v[1] == 0 &&
            avoidRect.vBottomRight.v[0] == 0 && avoidRect.vBottomRight.v[1] == 0)
            ++state.keyboard_positioned;
    }
    VR_STUB(VRMessageOverlayResponse, ShowMessageOverlay, const char *, const char *, const char *,
            const char *, const char *, const char *)
    void CloseMessageOverlay() override {}
};

#undef OVERLAY_PROPERTY
#undef OVERLAY_STUB
#undef VR_STUB
} // namespace ct_test
