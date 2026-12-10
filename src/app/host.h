#pragma once
#include "application.h"
#include "debug_log.h"
#include "instance.h"
#include "registration.h"
#include "controller/reader.h"
#include "steamvr/shortcuts.h"
#include "platform/linux/child.h"
#include "steamvr/steam_ui.h"
#include "ui/presentation.h"
#include <sys/stat.h>

namespace ct {
class NativeApplicationHost final : public ApplicationHost {
    Runtime &runtime_;
    ControllerReader &reader_;
    ui::Presentation &presentation_;
    std::filesystem::path root_, data_;
    DebugLog debug_;
    std::string version_;
    ChildFactory children_;
    SteamUiFactory steam_ui_;
    vr::IVRApplications &apps_;
    ApplicationRegistration registration_;
    std::unique_ptr<SteamUiSession> keyboard_;
    std::unique_ptr<SteamUiSession> system_input_;
    bool keyboard_pending_ = false;
    std::unique_ptr<ChildChannel> camera_switch_;
    std::unique_ptr<ChildChannel> update_job_;
    std::optional<double> update_idle_;
    double next_update_check_ = 0, update_started_ = 0;
    std::string update_error_;
    bool updater_available_;
    struct stat update_stamp_{};
    std::string update_state_, update_message_;
    void refresh_update_status();
    std::string system_serial_;
    uint32_t system_tap_ = 0;
    std::optional<double> system_confirmed_, system_sent_;
    void send_system_input(double now);
    std::optional<std::string> handle_keyboard(const std::vector<FilterEvent> &events);
    std::unique_ptr<OpenVrShortcutBackend> shortcut_backend_;
    std::unique_ptr<NativeShortcuts> shortcuts_;
    bool closed_ = false;
    NativeShortcuts &shortcuts();

  public:
    NativeApplicationHost(Runtime &runtime, ControllerReader &reader, const ApplicationLock &lock,
                          ui::Presentation &presentation, std::filesystem::path root,
                          std::filesystem::path data, ChildFactory children = {},
                          SteamUiFactory steam_ui = {});
    ~NativeApplicationHost() override;
    bool running();
    void send(ui::Command command) override;
    void events(std::vector<ui::Event> &events) override;
    void save(const Settings &options) override;
    void autostart(bool enabled) override;
    std::unique_ptr<TrackingSessionView>
    track(const Settings &options, const std::optional<TrackingResume> &resume) override;
    void shortcut(const std::string &action) override;
    std::optional<std::string> camera_switch_error(bool enabled) override;
    bool local_input() override;
    bool dashboard_input() override;
    bool system_input(bool enabled) override;
    void shortcut_progress(std::optional<double> amount) override;
    void request_keyboard() override;
    std::optional<std::string> keyboard_error() override;
    ui::AppInfo app_info() override;
    std::optional<ui::SoftwareUpdate> update_info(bool automatic, bool idle) override;
    void update(bool apply) override;
    void debug_action(bool save) override;
    void debug_state(bool awake, bool connected, bool session, bool acquired,
                     const std::string &status) override;
    bool debug_recording() const override {
        return debug_.recording();
    }
    void log(const std::string &message) override;
    void close_keyboard();
    void close();
};
} // namespace ct
