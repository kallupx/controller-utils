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

struct System : IVRSystem {
    State &state;
    explicit System(State &state = local_state) : state(state) {}
    void GetRecommendedRenderTargetSize(uint32_t *, uint32_t *) override {}
    VR_STUB(HmdMatrix44_t, GetProjectionMatrix, EVREye, float, float)
    void GetProjectionRaw(EVREye, float *, float *, float *, float *) override {}
    VR_STUB(bool, ComputeDistortion, EVREye, float, float, DistortionCoordinates_t *)
    VR_STUB(bool, ComputeDistortionSet, EVREye, EVRDistortionChannel, bool, uint32_t,
            const DistortionCoordinate_t *, DistortionCoordinate_t *)
    HmdMatrix34_t GetEyeToHeadTransform(EVREye eEye) override {
        HmdMatrix34_t pose{};
        for (int i = 0; i < 3; ++i)
            pose.m[i][i] = 1;
        pose.m[0][3] = eEye == Eye_Left ? -.0325f : .0325f;
        return pose;
    }
    VR_STUB(bool, GetTimeSinceLastVsync, float *, uint64_t *)
    VR_STUB(int32_t, GetD3D9AdapterIndex)
    void GetDXGIOutputInfo(int32_t *) override {}
    void GetOutputDevice(uint64_t *, ETextureType, VkInstance_T *) override {}
    VR_STUB(bool, IsDisplayOnDesktop)
    VR_STUB(bool, SetDisplayVisibility, bool)
    void GetDeviceToAbsoluteTrackingPose(ETrackingUniverseOrigin eOrigin,
                                         float fPredictedSecondsToPhotonsFromNow,
                                         VR_ARRAY_COUNT(unTrackedDevicePoseArrayCount)
                                             TrackedDevicePose_t *pTrackedDevicePoseArray,
                                         uint32_t unTrackedDevicePoseArrayCount) override {
        ++state.pose_calls;
        std::memset(pTrackedDevicePoseArray, 0,
                    sizeof(*pTrackedDevicePoseArray) * unTrackedDevicePoseArrayCount);
        if (state.head_valid && unTrackedDevicePoseArrayCount) {
            auto &pose = pTrackedDevicePoseArray[0];
            pose.bDeviceIsConnected = pose.bPoseIsValid = true;
            pose.eTrackingResult = TrackingResult_Running_OK;
            for (int i = 0; i < 3; ++i)
                pose.mDeviceToAbsoluteTracking.m[i][i] = 1;
        }
    }
    VR_STUB(HmdMatrix34_t, GetSeatedZeroPoseToStandingAbsoluteTrackingPose)
    HmdMatrix34_t GetRawZeroPoseToStandingAbsoluteTrackingPose() override {
        HmdMatrix34_t pose{};
        for (int i = 0; i < 3; ++i)
            pose.m[i][i] = 1;
        return pose;
    }
    VR_STUB(uint32_t, GetSortedTrackedDeviceIndicesOfClass, ETrackedDeviceClass,
            vr::TrackedDeviceIndex_t *, uint32_t, vr::TrackedDeviceIndex_t)
    VR_STUB(EDeviceActivityLevel, GetTrackedDeviceActivityLevel, vr::TrackedDeviceIndex_t)
    void ApplyTransform(TrackedDevicePose_t *, const TrackedDevicePose_t *,
                        const HmdMatrix34_t *) override {}
    VR_STUB(vr::TrackedDeviceIndex_t, GetTrackedDeviceIndexForControllerRole,
            vr::ETrackedControllerRole)
    VR_STUB(vr::ETrackedControllerRole, GetControllerRoleForTrackedDeviceIndex,
            vr::TrackedDeviceIndex_t)
    VR_STUB(ETrackedDeviceClass, GetTrackedDeviceClass, vr::TrackedDeviceIndex_t)
    VR_STUB(bool, IsTrackedDeviceConnected, vr::TrackedDeviceIndex_t)
    VR_STUB(bool, GetBoolTrackedDeviceProperty, vr::TrackedDeviceIndex_t, ETrackedDeviceProperty,
            ETrackedPropertyError *)
    VR_STUB(float, GetFloatTrackedDeviceProperty, vr::TrackedDeviceIndex_t, ETrackedDeviceProperty,
            ETrackedPropertyError *)
    VR_STUB(int32_t, GetInt32TrackedDeviceProperty, vr::TrackedDeviceIndex_t,
            ETrackedDeviceProperty, ETrackedPropertyError *)
    VR_STUB(uint64_t, GetUint64TrackedDeviceProperty, vr::TrackedDeviceIndex_t,
            ETrackedDeviceProperty, ETrackedPropertyError *)
    VR_STUB(HmdMatrix34_t, GetMatrix34TrackedDeviceProperty, vr::TrackedDeviceIndex_t,
            ETrackedDeviceProperty, ETrackedPropertyError *)
    VR_STUB(uint32_t, GetArrayTrackedDeviceProperty, vr::TrackedDeviceIndex_t,
            ETrackedDeviceProperty, PropertyTypeTag_t, void *, uint32_t, ETrackedPropertyError *)
    VR_STUB(uint32_t, GetStringTrackedDeviceProperty, vr::TrackedDeviceIndex_t,
            ETrackedDeviceProperty, char *, uint32_t, ETrackedPropertyError *)
    VR_STUB(const char *, GetPropErrorNameFromEnum, ETrackedPropertyError)
    VR_STUB(bool, PollNextEvent, VREvent_t *, uint32_t)
    VR_STUB(bool, PollNextEventWithPose, ETrackingUniverseOrigin, VREvent_t *, uint32_t,
            vr::TrackedDevicePose_t *)
    VR_STUB(bool, PollNextEventWithPoseAndOverlays, vr::ETrackingUniverseOrigin, VREvent_t *,
            uint32_t, TrackedDevicePose_t *, VROverlayHandle_t *)
    VR_STUB(const char *, GetEventTypeNameFromEnum, EVREventType)
    VR_STUB(HiddenAreaMesh_t, GetHiddenAreaMesh, EVREye, EHiddenAreaMeshType)
    VR_STUB(bool, GetEyeTrackedFoveationCenter, HmdVector2_t *, HmdVector2_t *)
    VR_STUB(bool, GetEyeTrackedFoveationCenterForProjection, const HmdMatrix44_t *, HmdVector2_t *)
    VR_STUB(bool, GetControllerState, vr::TrackedDeviceIndex_t, vr::VRControllerState_t *, uint32_t)
    VR_STUB(bool, GetControllerStateWithPose, ETrackingUniverseOrigin, vr::TrackedDeviceIndex_t,
            vr::VRControllerState_t *, uint32_t, TrackedDevicePose_t *)
    void TriggerHapticPulse(vr::TrackedDeviceIndex_t, uint32_t, unsigned short) override {}
    VR_STUB(const char *, GetButtonIdNameFromEnum, EVRButtonId)
    VR_STUB(const char *, GetControllerAxisTypeNameFromEnum, EVRControllerAxisType)
    VR_STUB(bool, IsInputAvailable)
    VR_STUB(bool, IsSteamVRDrawingControllers)
    VR_STUB(bool, ShouldApplicationPause)
    VR_STUB(bool, ShouldApplicationReduceRenderingWork)
    VR_STUB(vr::EVRFirmwareError, PerformFirmwareUpdate, vr::TrackedDeviceIndex_t)
    void AcknowledgeQuit_Exiting() override {}
    VR_STUB(uint32_t, GetAppContainerFilePaths, char *, uint32_t)
    VR_STUB(const char *, GetRuntimeVersion)
    VR_STUB(vr::EVRInitError, SetSDKVersion, uint32_t, uint32_t, uint32_t)
};
struct Applications : IVRApplications {
    State &state;
    explicit Applications(State &state = local_state) : state(state) {}
    VR_STUB(EVRApplicationError, AddApplicationManifest, const char *, bool)
    VR_STUB(EVRApplicationError, RemoveApplicationManifest, const char *)
    VR_STUB(bool, IsApplicationInstalled, const char *)
    VR_STUB(uint32_t, GetApplicationCount)
    VR_STUB(EVRApplicationError, GetApplicationKeyByIndex, uint32_t, char *, uint32_t)
    VR_STUB(EVRApplicationError, GetApplicationKeyByProcessId, uint32_t, char *, uint32_t)
    VR_STUB(EVRApplicationError, LaunchApplication, const char *)
    VR_STUB(EVRApplicationError, LaunchTemplateApplication, const char *, const char *,
            const AppOverrideKeys_t *, uint32_t)
    VR_STUB(vr::EVRApplicationError, LaunchApplicationFromMimeType, const char *, const char *)
    VR_STUB(EVRApplicationError, LaunchDashboardOverlay, const char *)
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
    EVRApplicationError SetApplicationAutoLaunch(const char *pchAppKey, bool bAutoLaunch) override {
        ++state.startup_calls;
        if (state.startup_failure)
            return VRApplicationError_UnknownApplication;
        state.startup_enabled = bAutoLaunch;
        return VRApplicationError_None;
    }
    bool GetApplicationAutoLaunch(const char *pchAppKey) override {
        return state.startup_enabled;
    }
    VR_STUB(EVRApplicationError, SetDefaultApplicationForMimeType, const char *, const char *)
    VR_STUB(bool, GetDefaultApplicationForMimeType, const char *, char *, uint32_t)
    VR_STUB(bool, GetApplicationSupportedMimeTypes, const char *, char *, uint32_t)
    VR_STUB(uint32_t, GetApplicationsThatSupportMimeType, const char *, char *, uint32_t)
    VR_STUB(uint32_t, GetApplicationLaunchArguments, uint32_t, char *, uint32_t)
    VR_STUB(EVRApplicationError, GetStartingApplication, char *, uint32_t)
    VR_STUB(EVRSceneApplicationState, GetSceneApplicationState)
    VR_STUB(EVRApplicationError, PerformApplicationPrelaunchCheck, const char *)
    VR_STUB(const char *, GetSceneApplicationStateNameFromEnum, EVRSceneApplicationState)
    VR_STUB(EVRApplicationError, LaunchInternalProcess, const char *, const char *, const char *)
    VR_STUB(EVRApplicationError, RegisterSubprocess, uint32_t)
    uint32_t GetCurrentSceneProcessId() override {
        return state.scene ? 42 : 0;
    }
};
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
    EVROverlayError CreateOverlay(const char *pchOverlayKey, const char *pchOverlayName,
                                  VROverlayHandle_t *pOverlayHandle) override {
        if (state.overlay_failure)
            return VROverlayError_RequestFailed;
        *pOverlayHandle = ++state.next_overlay;
        ++state.overlays_created;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, CreateSubviewOverlay, VROverlayHandle_t, const char *, const char *,
            VROverlayHandle_t *)
    EVROverlayError DestroyOverlay(VROverlayHandle_t ulOverlayHandle) override {
        ++state.overlays_destroyed;
        return VROverlayError_None;
    }
    VR_STUB(uint32_t, GetOverlayKey, VROverlayHandle_t, char *, uint32_t, EVROverlayError *)
    VR_STUB(uint32_t, GetOverlayName, VROverlayHandle_t, char *, uint32_t, EVROverlayError *)
    VR_STUB(EVROverlayError, SetOverlayName, VROverlayHandle_t, const char *)
    VR_STUB(EVROverlayError, GetOverlayImageData, VROverlayHandle_t, void *, uint32_t, uint32_t *,
            uint32_t *)
    VR_STUB(const char *, GetOverlayErrorNameFromEnum, EVROverlayError)
    VR_STUB(EVROverlayError, SetOverlayRenderingPid, VROverlayHandle_t, uint32_t)
    VR_STUB(uint32_t, GetOverlayRenderingPid, VROverlayHandle_t)
    VR_STUB(EVROverlayError, SetOverlayFlag, VROverlayHandle_t, VROverlayFlags, bool)
    VR_STUB(EVROverlayError, GetOverlayFlag, VROverlayHandle_t, VROverlayFlags, bool *)
    VR_STUB(EVROverlayError, GetOverlayFlags, VROverlayHandle_t, uint32_t *)
    VR_STUB(EVROverlayError, SetOverlayColor, VROverlayHandle_t, float, float, float)
    VR_STUB(EVROverlayError, GetOverlayColor, VROverlayHandle_t, float *, float *, float *)
    VR_STUB(EVROverlayError, SetOverlayAlpha, VROverlayHandle_t, float)
    VR_STUB(EVROverlayError, GetOverlayAlpha, VROverlayHandle_t, float *)
    VR_STUB(EVROverlayError, SetOverlayTexelAspect, VROverlayHandle_t, float)
    VR_STUB(EVROverlayError, GetOverlayTexelAspect, VROverlayHandle_t, float *)
    VR_STUB(EVROverlayError, SetOverlaySortOrder, VROverlayHandle_t, uint32_t)
    VR_STUB(EVROverlayError, GetOverlaySortOrder, VROverlayHandle_t, uint32_t *)
    EVROverlayError SetOverlayWidthInMeters(VROverlayHandle_t ulOverlayHandle,
                                            float fWidthInMeters) override {
        state.overlay_widths.at(ulOverlayHandle) = fWidthInMeters;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, GetOverlayWidthInMeters, VROverlayHandle_t, float *)
    VR_STUB(EVROverlayError, SetOverlayCurvature, VROverlayHandle_t, float)
    VR_STUB(EVROverlayError, GetOverlayCurvature, VROverlayHandle_t, float *)
    VR_STUB(EVROverlayError, SetOverlayPreCurvePitch, VROverlayHandle_t, float)
    VR_STUB(EVROverlayError, GetOverlayPreCurvePitch, VROverlayHandle_t, float *)
    VR_STUB(EVROverlayError, SetOverlayTextureColorSpace, VROverlayHandle_t, EColorSpace)
    VR_STUB(EVROverlayError, GetOverlayTextureColorSpace, VROverlayHandle_t, EColorSpace *)
    VR_STUB(EVROverlayError, SetOverlayTextureBounds, VROverlayHandle_t, const VRTextureBounds_t *)
    VR_STUB(EVROverlayError, GetOverlayTextureBounds, VROverlayHandle_t, VRTextureBounds_t *)
    VR_STUB(EVROverlayError, GetOverlayTransformType, VROverlayHandle_t, VROverlayTransformType *)
    VR_STUB(EVROverlayError, SetOverlayTransformAbsolute, VROverlayHandle_t,
            ETrackingUniverseOrigin, const HmdMatrix34_t *)
    VR_STUB(EVROverlayError, GetOverlayTransformAbsolute, VROverlayHandle_t,
            ETrackingUniverseOrigin *, HmdMatrix34_t *)
    VR_STUB(EVROverlayError, SetOverlayTransformTrackedDeviceRelative, VROverlayHandle_t,
            TrackedDeviceIndex_t, const HmdMatrix34_t *)
    VR_STUB(EVROverlayError, GetOverlayTransformTrackedDeviceRelative, VROverlayHandle_t,
            TrackedDeviceIndex_t *, HmdMatrix34_t *)
    VR_STUB(EVROverlayError, SetOverlayTransformTrackedDeviceComponent, VROverlayHandle_t,
            TrackedDeviceIndex_t, const char *)
    VR_STUB(EVROverlayError, GetOverlayTransformTrackedDeviceComponent, VROverlayHandle_t,
            TrackedDeviceIndex_t *, char *, uint32_t)
    VR_STUB(EVROverlayError, SetOverlayTransformCursor, VROverlayHandle_t, const HmdVector2_t *)
    VR_STUB(vr::EVROverlayError, GetOverlayTransformCursor, VROverlayHandle_t, HmdVector2_t *)
    VR_STUB(vr::EVROverlayError, SetOverlayTransformProjection, VROverlayHandle_t,
            ETrackingUniverseOrigin, const HmdMatrix34_t *, const VROverlayProjection_t *,
            vr::EVREye)
    VR_STUB(EVROverlayError, SetSubviewPosition, VROverlayHandle_t, float, float)
    EVROverlayError ShowOverlay(VROverlayHandle_t ulOverlayHandle) override {
        ++state.overlays_shown;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, HideOverlay, VROverlayHandle_t)
    VR_STUB(bool, IsOverlayVisible, VROverlayHandle_t)
    EVROverlayError GetTransformForOverlayCoordinates(VROverlayHandle_t ulOverlayHandle,
                                                      ETrackingUniverseOrigin eTrackingOrigin,
                                                      HmdVector2_t coordinatesInOverlay,
                                                      HmdMatrix34_t *pmatTransform) override {
        *pmatTransform = {};
        for (int i = 0; i < 3; ++i)
            pmatTransform->m[i][i] = 1;
        pmatTransform->m[1][3] =
            coordinatesInOverlay.v[1] * state.overlay_widths.at(ulOverlayHandle);
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, WaitFrameSync, uint32_t)
    VR_STUB(bool, PollNextOverlayEvent, VROverlayHandle_t, VREvent_t *, uint32_t)
    VR_STUB(EVROverlayError, GetOverlayInputMethod, VROverlayHandle_t, VROverlayInputMethod *)
    VR_STUB(EVROverlayError, SetOverlayInputMethod, VROverlayHandle_t, VROverlayInputMethod)
    VR_STUB(EVROverlayError, GetOverlayMouseScale, VROverlayHandle_t, HmdVector2_t *)
    VR_STUB(EVROverlayError, SetOverlayMouseScale, VROverlayHandle_t, const HmdVector2_t *)
    VR_STUB(bool, ComputeOverlayIntersection, VROverlayHandle_t,
            const VROverlayIntersectionParams_t *, VROverlayIntersectionResults_t *)
    VR_STUB(bool, IsHoverTargetOverlay, VROverlayHandle_t)
    VR_STUB(EVROverlayError, SetOverlayIntersectionMask, VROverlayHandle_t,
            VROverlayIntersectionMaskPrimitive_t *, uint32_t, uint32_t)
    VR_STUB(EVROverlayError, TriggerLaserMouseHapticVibration, VROverlayHandle_t, float, float,
            float)
    VR_STUB(EVROverlayError, SetOverlayCursor, VROverlayHandle_t, VROverlayHandle_t)
    VR_STUB(EVROverlayError, SetOverlayCursorPositionOverride, VROverlayHandle_t,
            const HmdVector2_t *)
    VR_STUB(EVROverlayError, ClearOverlayCursorPositionOverride, VROverlayHandle_t)
    EVROverlayError SetOverlayTexture(VROverlayHandle_t ulOverlayHandle,
                                      const Texture_t *pTexture) override {
        ++state.textures_submitted;
        return VROverlayError_None;
    }
    VR_STUB(EVROverlayError, ClearOverlayTexture, VROverlayHandle_t)
    VR_STUB(EVROverlayError, SetOverlayRaw, VROverlayHandle_t, void *, uint32_t, uint32_t, uint32_t)
    VR_STUB(EVROverlayError, SetOverlayFromFile, VROverlayHandle_t, const char *)
    VR_STUB(EVROverlayError, GetOverlayTexture, VROverlayHandle_t, void **, void *, uint32_t *,
            uint32_t *, uint32_t *, ETextureType *, EColorSpace *, VRTextureBounds_t *)
    VR_STUB(EVROverlayError, ReleaseNativeOverlayHandle, VROverlayHandle_t, void *)
    EVROverlayError GetOverlayTextureSize(VROverlayHandle_t ulOverlayHandle, uint32_t *pWidth,
                                          uint32_t *pHeight) override {
        *pWidth = *pHeight = 128;
        return VROverlayError_None;
    }
    EVROverlayError CreateDashboardOverlay(const char *pchOverlayKey,
                                           const char *pchOverlayFriendlyName,
                                           VROverlayHandle_t *pMainHandle,
                                           VROverlayHandle_t *pThumbnailHandle) override {
        *pMainHandle = ++state.next_overlay;
        *pThumbnailHandle = ++state.next_overlay;
        state.overlays_created += 2;
        return VROverlayError_None;
    }
    VR_STUB(bool, IsDashboardVisible)
    VR_STUB(bool, IsActiveDashboardOverlay, VROverlayHandle_t)
    VR_STUB(EVROverlayError, SetDashboardOverlaySceneProcess, VROverlayHandle_t, uint32_t)
    VR_STUB(EVROverlayError, GetDashboardOverlaySceneProcess, VROverlayHandle_t, uint32_t *)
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
        if (state.keyboard_failure)
            return VROverlayError_RequestFailed;
        return {};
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

#undef VR_STUB
} // namespace ct_test
