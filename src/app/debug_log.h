#pragma once
#include "platform/linux/child.h"
#include "platform/linux/resource.h"
#include "ui/messages.h"

namespace ct {
class DebugLog {
    std::filesystem::path data_;
    std::string id_, notice_, last_status_;
    std::optional<std::array<bool, 4>> last_state_;
    FileDescriptor peer_;
    bool recording_ = false;
    std::unique_ptr<ChildChannel> job_;

  public:
    explicit DebugLog(const std::filesystem::path &data);
    bool recording() const {
        return recording_;
    }
    void event(const std::string &message);
    void state(bool awake, bool connected, bool session, bool acquired, const std::string &status);
    void action(bool save_only, const ChildFactory &children);
    ui::AppInfo info(const std::string &version);
};
} // namespace ct
