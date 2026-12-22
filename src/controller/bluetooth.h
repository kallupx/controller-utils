#pragma once
#include "platform/linux/resource.h"
#include <cstdint>
#include <memory>
struct sd_bus;

namespace ct {
struct BusUnref {
    void operator()(sd_bus *bus) const;
};
struct BluetoothReports {
    std::unique_ptr<sd_bus, BusUnref> bus;
    FileDescriptor socket;
    uint8_t id = 0;
};

// Triton sends state through its Valve GATT service while this notification socket is open.
BluetoothReports acquire_bluetooth_reports(int hid, uint8_t report_id);
// Clear any persisted Valve GATT notification state so reports return to hidraw.
bool reset_bluetooth_reports(int hid);
} // namespace ct
