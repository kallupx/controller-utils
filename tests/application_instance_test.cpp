#include "test_harness.h"
#include "app/instance.h"
#include "platform/linux/files.h"
#include "platform/linux/signals.h"
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>

namespace {
int serve(const std::filesystem::path &path, int ready, int ack) {
    ct::SignalQueue signals{SIGUSR1, SIGINT, SIGTERM, SIGHUP};
    ct::ApplicationLock owner(path);
    if (!owner.primary() || !(fcntl(owner.descriptor(), F_GETFD) & FD_CLOEXEC))
        return 1;
    owner.publish();
    if (write(ready, "r", 1) != 1)
        return 2;
    for (;;) {
        pollfd event{signals.descriptor(), POLLIN, 0};
        if (poll(&event, 1, 3000) <= 0)
            return 3;
        while (auto signal = signals.receive()) {
            if (*signal == SIGUSR1) {
                if (write(ack, "s", 1) != 1)
                    return 4;
            } else
                return 0;
        }
    }
}
void exited(pid_t child) {
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
void conversation(const std::filesystem::path &path, const std::filesystem::path &executable) {
    int ready[2], ack[2];
    CHECK(pipe(ready) == 0 && pipe(ack) == 0);
    const auto child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(ready[0]);
        close(ack[0]);
        _exit(serve(path, ready[1], ack[1]));
    }
    close(ready[1]);
    close(ack[1]);
    ct::FileDescriptor ready_input(ready[0]), ack_input(ack[0]);
    char value = 0;
    CHECK(read(ready_input.get(), &value, 1) == 1 && value == 'r');
    {
        ct::ApplicationLock secondary(path);
        CHECK(!secondary.primary());
        CHECK_THROWS(std::exception, secondary.publish());
        CHECK(!secondary.show_running(std::filesystem::canonical("/usr/bin/sleep"), 0));
        CHECK(secondary.show_running(executable, .2));
        CHECK(read(ack_input.get(), &value, 1) == 1 && value == 's');
        for (auto timeout : {-1., std::numeric_limits<double>::quiet_NaN()})
            CHECK_THROWS(std::invalid_argument, secondary.show_running(executable, timeout));
        CHECK(kill(child, SIGTERM) == 0);
        exited(child);
    }
    ct::ApplicationLock replacement(path);
    CHECK(replacement.primary());
}
} // namespace
TEST(application_instance, behavior) {
    const ct::test::TempDir directory("controller-utils-instance");
    const auto &root = directory.path;
    const auto executable = std::filesystem::canonical("/proc/self/exe");
    for (unsigned i = 0; i < 5; ++i)
        conversation(root / "app.lock", executable);
    {
        const auto child = fork();
        CHECK(child >= 0);
        if (!child) {
            sigset_t mask;
            sigemptyset(&mask);
            sigaddset(&mask, SIGUSR1);
            CHECK(pthread_sigmask(SIG_UNBLOCK, &mask, nullptr) == 0);
            ct::ApplicationLock early(root / "early.lock");
            CHECK_THROWS(std::exception, early.publish());
            const auto pid = std::to_string(getpid());
            CHECK(write(early.descriptor(), pid.data(), pid.size()) == ssize_t(pid.size()));
            ct::ApplicationLock secondary(root / "early.lock");
            CHECK(!secondary.show_running(executable, 0));
            _exit(0);
        }
        exited(child);
    }
    {
        sigset_t previous;
        CHECK(pthread_sigmask(SIG_BLOCK, nullptr, &previous) == 0);
        {
            ct::SignalQueue signals{SIGUSR1, SIGHUP};
            CHECK(!signals.receive());
            CHECK(kill(getpid(), SIGUSR1) == 0 && signals.receive() == SIGUSR1);
            CHECK(kill(getpid(), SIGHUP) == 0 && signals.receive() == SIGHUP);
            ct::ApplicationLock owner(root / "owned.lock");
            owner.publish();
            CHECK(!owner.show_running(executable, 0));
            CHECK(unlink((root / "owned.lock").c_str()) == 0);
            ct::atomic_write(root / "owned.lock", "replacement");
            CHECK_THROWS(std::exception, owner.publish());
            CHECK(ct::read_file(root / "owned.lock", 100) == "replacement");
        }
        sigset_t restored;
        CHECK(pthread_sigmask(SIG_BLOCK, nullptr, &restored) == 0);
        for (int signal = 1; signal < NSIG; ++signal)
            CHECK(sigismember(&previous, signal) == sigismember(&restored, signal));
        for (auto signal : {SIGKILL, SIGSTOP, 0})
            CHECK_THROWS(std::invalid_argument, ct::SignalQueue{signal});
    }
    {
        ct::atomic_write(root / "original", "keep");
        std::filesystem::create_symlink(root / "original", root / "symlink");
        std::filesystem::create_hard_link(root / "original", root / "hardlink");
        ct::atomic_write(root / "writable", "keep", 0666);
        CHECK(std::filesystem::create_directory(root / "unsafe"));
        CHECK(chmod((root / "unsafe").c_str(), 0777) == 0);
        CHECK_THROWS(std::exception, ct::ApplicationLock(root / "unsafe/app.lock"));
        CHECK(!std::filesystem::exists(root / "unsafe/app.lock"));
        std::filesystem::create_directory_symlink(root / "unsafe", root / "linked-directory");
        CHECK(mkfifo((root / "fifo").c_str(), 0600) == 0);
        for (auto path : {"symlink", "hardlink", "writable", "linked-directory/app.lock", "fifo"})
            CHECK_THROWS(std::exception, ct::ApplicationLock(root / path));
        CHECK_EQ(ct::read_file(root / "original", 100), "keep");
        CHECK_THROWS(std::invalid_argument, ct::ApplicationLock("relative.lock"));
        ct::atomic_write(root / "stale.lock", "invalid-pid");
        ct::ApplicationLock stale(root / "stale.lock"), secondary(root / "stale.lock");
        CHECK(!secondary.show_running(executable, 0));
    }
}
