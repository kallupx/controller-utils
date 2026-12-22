#pragma once
#include <cstdint>
#include <variant>
#include <vector>
#include "steam_ui_transport.h"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace ct {
struct FilterRequest {
    bool enabled = false;
    bool details = false, typing = false;
    uint8_t touches = 0;
    bool held = false;
    bool system_only = false;
    uint32_t tap = 0;
};
struct FilterState {
    bool active;
    int index;
    std::string serial;
    double time;
    std::string keyboard_health = "off";
    std::string keyboard_overlay = {};
};
struct FilterError {
    std::string message;
};
using FilterEvent = std::variant<FilterState, FilterError>;

class SteamUiSession {
  public:
    virtual ~SteamUiSession() = default;
    virtual bool running() const = 0;
    virtual void send(const FilterRequest &request) = 0;
    virtual void request_keyboard() {}
    virtual std::vector<FilterEvent> poll() = 0;
    virtual std::vector<FilterEvent> poll_keyboard() {
        return {};
    }
    virtual void close() = 0;
};
using SteamUiFactory = std::function<std::unique_ptr<SteamUiSession>(const std::string &, bool)>;

class SteamUiClient final : public SteamUiSession {
    std::string serial_, owner_;
    bool keyboard_only_;
    SteamUiConnect connect_;
    std::function<double()> clock_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    FilterRequest request_;
    double heartbeat_ = -1e30;
    bool immediate_ = false, keyboard_requested_ = false, stopping_ = false, running_ = true;
    std::vector<FilterEvent> events_, keyboard_events_;
    std::optional<std::string> terminal_error_, cleanup_error_;
    std::thread worker_;
    void publish(FilterEvent event);
    void publish_keyboard(FilterEvent event);
    void run();

  public:
    SteamUiClient(std::string serial, bool keyboard_only = false, SteamUiConnect connect = {},
                  std::function<double()> monotonic = {});
    ~SteamUiClient() override;
    SteamUiClient(const SteamUiClient &) = delete;
    SteamUiClient &operator=(const SteamUiClient &) = delete;
    bool running() const override;
    void send(const FilterRequest &request) override;
    void request_keyboard() override;
    std::vector<FilterEvent> poll() override;
    std::vector<FilterEvent> poll_keyboard() override;
    void close() override;
};
} // namespace ct
