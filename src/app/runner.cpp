#include "runner.h"
#include <cerrno>
#include <cmath>
#include <exception>
#include <system_error>

namespace ct {
int run_application(NativeApplicationHost &host, Runtime &runtime, ControllerReader &reader,
                    SignalQueue &signals, const std::filesystem::path &data, bool background) {
    Application application(host, load_settings(data / "settings.json"), background);
    std::exception_ptr failure;
    std::vector<ControllerInput> reports;
    try {
        while (application.running() && host.running()) {
            while (const auto signal = signals.receive()) {
                if (*signal == SIGUSR1)
                    application.show_settings();
                else
                    application.stop();
            }
            if (!application.running())
                break;
            const auto awake = bool(runtime.head_pose());
            reader.poll(awake, reports);
            application.step(awake, reader.connected(), reports);
            if (!application.running() || !host.running())
                break;
            const auto devices = reader.pollfds();
            pollfd pending[] = {{signals.descriptor(), POLLIN, 0}, devices[0], devices[1]};
            if (poll(pending, std::size(pending), int(std::ceil(application.cadence() * 1000))) <
                    0 &&
                errno != EINTR)
                throw std::system_error(errno, std::generic_category(),
                                        "wait for controller input");
        }
    } catch (...) {
        failure = std::current_exception();
    }
    const auto attempt = [&](const auto &operation) {
        try {
            operation();
        } catch (...) {
            if (!failure)
                failure = std::current_exception();
        }
    };
    attempt([&] { host.close_keyboard(); });
    attempt([&] { application.close(); });
    attempt([&] { host.close(); });
    reader.close();
    if (failure)
        std::rethrow_exception(failure);
    return 0;
}
} // namespace ct
