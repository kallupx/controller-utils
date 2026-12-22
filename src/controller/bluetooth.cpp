#include "bluetooth.h"
#include <array>
#include <cctype>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <systemd/sd-bus.h>

namespace ct {
void BusUnref::operator()(sd_bus *bus) const {
    sd_bus_unref(bus);
}
namespace {
using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;
constexpr char Bluez[] = "org.bluez";
constexpr char Characteristic[] = "org.bluez.GattCharacteristic1";

std::string device_component(int hid) {
    std::array<char, 32> address{};
    if (ioctl(hid, HIDIOCGRAWUNIQ(address.size()), address.data()) < 0 || address[17])
        return {};
    std::string path = "/dev_";
    for (unsigned i = 0; i < 17; ++i) {
        const auto c = static_cast<unsigned char>(address[i]);
        if ((i % 3 == 2) ? c != ':' : !std::isxdigit(c))
            return {};
        path += c == ':' ? '_' : char(std::toupper(c));
    }
    return path + "/";
}

constexpr std::array<std::string_view, 2> ReportUuids{"100f6c7a-1735-4313-b402-38567131e5f3",
                                                      "100f6c7c-1735-4313-b402-38567131e5f3"};
std::unique_ptr<sd_bus, BusUnref> open_bus() {
    sd_bus *raw = nullptr;
    if (sd_bus_open_system(&raw) < 0)
        return {};
    std::unique_ptr<sd_bus, BusUnref> bus(raw);
    if (sd_bus_set_method_call_timeout(raw, 150000) < 0)
        return {};
    return bus;
}
std::array<std::string, 2> report_paths(sd_bus *bus, const std::string &device) {
    sd_bus_message *raw = nullptr;
    if (sd_bus_call_method(bus, Bluez, "/", "org.freedesktop.DBus.ObjectManager",
                           "GetManagedObjects", nullptr, &raw, "") < 0)
        return {};
    Message reply(raw, sd_bus_message_unref);
    if (sd_bus_message_enter_container(raw, 'a', "{oa{sa{sv}}}") <= 0)
        return {};
    std::array<std::string, 2> matches;
    std::array<bool, 2> duplicate{};
    while (sd_bus_message_enter_container(raw, 'e', "oa{sa{sv}}") > 0) {
        const char *object = nullptr;
        if (sd_bus_message_read(raw, "o", &object) <= 0)
            return {};
        std::string_view path(object);
        if (path.find(device) == path.npos) {
            if (sd_bus_message_skip(raw, "a{sa{sv}}") < 0)
                return {};
        } else {
            if (sd_bus_message_enter_container(raw, 'a', "{sa{sv}}") <= 0)
                return {};
            while (sd_bus_message_enter_container(raw, 'e', "sa{sv}") > 0) {
                const char *iface = nullptr;
                if (sd_bus_message_read(raw, "s", &iface) <= 0)
                    return {};
                if (std::string_view(iface) == Characteristic) {
                    if (sd_bus_message_enter_container(raw, 'a', "{sv}") <= 0)
                        return {};
                    while (sd_bus_message_enter_container(raw, 'e', "sv") > 0) {
                        const char *key = nullptr;
                        if (sd_bus_message_read(raw, "s", &key) <= 0)
                            return {};
                        if (std::string_view(key) == "UUID") {
                            const char *value = nullptr;
                            if (sd_bus_message_read(raw, "v", "s", &value) <= 0)
                                return {};
                            for (size_t i = 0; i < ReportUuids.size(); ++i)
                                if (value == ReportUuids[i]) {
                                    duplicate[i] |= !matches[i].empty();
                                    matches[i] = path;
                                }
                        } else if (sd_bus_message_skip(raw, "v") < 0)
                            return {};
                        if (sd_bus_message_exit_container(raw) < 0)
                            return {};
                    }
                    if (sd_bus_message_exit_container(raw) < 0)
                        return {};
                } else if (sd_bus_message_skip(raw, "a{sv}") < 0)
                    return {};
                if (sd_bus_message_exit_container(raw) < 0)
                    return {};
            }
            if (sd_bus_message_exit_container(raw) < 0)
                return {};
        }
        if (sd_bus_message_exit_container(raw) < 0)
            return {};
    }
    for (size_t i = 0; i < matches.size(); ++i)
        if (duplicate[i])
            matches[i].clear();
    return matches;
}
Message acquire_notify(sd_bus *bus, const std::string &path) {
    sd_bus_message *response = nullptr;
    if (!path.empty())
        sd_bus_call_method(bus, Bluez, path.c_str(), Characteristic, "AcquireNotify", nullptr,
                           &response, "a{sv}", 0);
    return Message(response, sd_bus_message_unref);
}
} // namespace

BluetoothReports acquire_bluetooth_reports(int hid, uint8_t report_id) {
    if (report_id != 0x45 && report_id != 0x47)
        return {};
    const auto device = device_component(hid);
    if (device.empty())
        return {};
    BluetoothReports result;
    result.bus = open_bus();
    if (!result.bus)
        return {};
    const auto paths = report_paths(result.bus.get(), device);
    const auto reply = acquire_notify(result.bus.get(), paths[report_id == 0x47]);
    int fd = -1;
    uint16_t mtu = 0;
    if (!reply || sd_bus_message_read(reply.get(), "hq", &fd, &mtu) <= 0 || mtu < 48)
        return {};
    result.socket.reset(fcntl(fd, F_DUPFD_CLOEXEC, 3));
    if (!result.socket)
        return {};
    result.id = report_id;
    return result;
}

bool reset_bluetooth_reports(int hid) {
    const auto device = device_component(hid);
    if (device.empty())
        return false;
    const auto bus = open_bus();
    if (!bus)
        return false;
    bool reset = false;
    for (const auto &path : report_paths(bus.get(), device)) {
        const auto reply = acquire_notify(bus.get(), path);
        int fd = -1;
        uint16_t mtu = 0;
        if (reply && sd_bus_message_read(reply.get(), "hq", &fd, &mtu) > 0 && fd >= 0)
            reset = true;
    }
    return reset;
}
} // namespace ct
