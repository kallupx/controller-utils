#pragma once
#include "report.h"
#include "bluetooth.h"
#include "platform/linux/resource.h"
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <poll.h>
#include <vector>

namespace ct {
enum class ControllerConnection { Puck, Bluetooth };

struct HidPacket {
    std::array<uint8_t, 64> data{};
    uint8_t size = 0;
};

class HidTransport {
  public:
    virtual ~HidTransport() = default;
    virtual void send(const std::array<uint8_t, 64> &report) = 0;
    virtual std::array<uint8_t, 64> feature() = 0;
    virtual std::optional<HidPacket> receive(double timeout) = 0;
    virtual double now() = 0;
    virtual void wait(double seconds) = 0;
    virtual bool menu_reports(bool) {
        return false;
    }
    virtual bool reset_menu_reports() {
        return false;
    }
    virtual std::array<pollfd, 2> pollfds() const {
        return {{{-1, POLLIN, 0}, {-1, POLLIN, 0}}};
    }
    virtual void close() noexcept = 0;
};

class LinuxHidTransport final : public HidTransport {
    FileDescriptor descriptor_;
    BluetoothReports menu_;
    uint8_t hid_report_ = 0;
    double menu_retry_ = 0, menu_started_ = 0;
    bool bluetooth_ = false;

  public:
    static std::optional<std::filesystem::path>
    discover(ControllerConnection connection,
             const std::filesystem::path &sysfs = "/sys/class/hidraw",
             const std::filesystem::path &devices = "/dev");
    explicit LinuxHidTransport(ControllerConnection connection);
    LinuxHidTransport(ControllerConnection connection, const std::filesystem::path &path);
    void send(const std::array<uint8_t, 64> &report) override;
    std::array<uint8_t, 64> feature() override;
    std::optional<HidPacket> receive(double timeout) override;
    double now() override;
    void wait(double seconds) override;
    bool menu_reports(bool enabled) override;
    bool reset_menu_reports() override;
    std::array<pollfd, 2> pollfds() const override;
    void close() noexcept override;
};

class ControllerDevice {
    std::unique_ptr<HidTransport> transport_;
    bool closed_ = false;
    std::optional<std::string> serial_;
    std::array<uint8_t, 64> query(uint8_t opcode, const std::vector<uint8_t> &payload);
    std::vector<ControllerInput> collect(double duration);

  public:
    struct Cleanup {
        std::optional<uint16_t> ir_returned_to_read_value;
        bool device_disconnected = false;
        std::optional<bool> imu_disabled_behavior_verified;
    } cleanup;
    bool changed_imu = false;
    std::optional<uint16_t> old_brightness;
    explicit ControllerDevice(ControllerConnection connection);
    explicit ControllerDevice(std::unique_ptr<HidTransport> transport);
    ControllerDevice(const ControllerDevice &) = delete;
    ControllerDevice &operator=(const ControllerDevice &) = delete;
    ~ControllerDevice();
    std::string serial();
    std::optional<ControllerInput> read(double timeout);
    std::array<pollfd, 2> pollfds() const {
        return transport_->pollfds();
    }
    bool menu_reports(bool enabled) {
        return !closed_ && transport_->menu_reports(enabled);
    }
    void enable_imu();
    void resume_imu();
    void enable_ir(unsigned brightness = 100);
    void restore();
    void close();
};
} // namespace ct
