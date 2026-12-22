#include "reader.h"
#include "platform/linux/error.h"
#include <stdexcept>
#include <system_error>

namespace ct {
namespace {
std::shared_ptr<ControllerDevice> open_bluetooth() {
    constexpr auto Bluetooth = ControllerConnection::Bluetooth;
    if (auto path = LinuxHidTransport::discover(Bluetooth))
        return std::make_shared<ControllerDevice>(
            std::make_unique<LinuxHidTransport>(Bluetooth, *path));
    return {};
}
} // namespace
ControllerReader::ControllerReader(std::function<std::shared_ptr<ControllerDevice>()> open,
                                   std::function<double()> monotonic)
    : open_(open ? std::move(open) : open_bluetooth),
      monotonic_(monotonic ? std::move(monotonic) : monotonic_time) {}

std::vector<ControllerInput> ControllerReader::poll(bool awake) {
    std::vector<ControllerInput> reports;
    poll(awake, reports);
    return reports;
}
std::array<pollfd, 2> ControllerReader::pollfds() const {
    return device_ ? device_->pollfds() : std::array<pollfd, 2>{{{-1, POLLIN, 0}, {-1, POLLIN, 0}}};
}
void ControllerReader::poll(bool awake, std::vector<ControllerInput> &reports) {
    reports.clear();
    if (!awake) {
        close();
        return;
    }
    if (!device_) {
        const auto now = monotonic_();
        if (now < retry_)
            return;
        retry_ = now + 1;
        try {
            auto device = open_();
            if (!device)
                return;
            device->serial();
            device_ = std::move(device);
        } catch (const std::runtime_error &) {
            return;
        }
    }
    try {
        for (unsigned i = 0; i < 128; ++i) {
            auto sample = device_->read(0);
            if (!sample)
                break;
            reports.push_back(*sample);
        }
    } catch (const std::system_error &) {
        close();
        reports.clear();
    } catch (const ConnectionError &) {
        close();
        reports.clear();
    }
}
} // namespace ct
