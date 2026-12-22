#include "test_harness.h"
#include "fake_openvr.h"
#include "platform/linux/process.h"
#include "platform/linux/files.h"
#include "app/settings.h"
#include "platform/linux/resource.h"
#include "steamvr/runtime.h"
#include "steamvr/module.h"
#include "steamvr/shortcuts.h"
#include <cassert>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <tuple>

namespace {
template <class Function> void rejects(Function function, std::string_view message) {
    bool rejected = false;
    try {
        function();
    } catch (const std::exception &error) {
        rejected = std::string_view(error.what()).find(message) != std::string_view::npos;
    }
    assert(rejected);
}
} // namespace
TEST(platform_runtime, behavior) {
    const ct::test::TempDir directory("platform");
    const auto &root = directory.path;
    const auto settings = root / "data/settings.json";
    ct::atomic_write(settings, "abc");
    assert(ct::read_file(settings, 3) == "abc");
    assert(ct::sha256_bytes("abc", 3) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(ct::sha256_bytes(nullptr, 0) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    rejects([] { ct::sha256_bytes(nullptr, 1); }, "invalid digest");
    assert((std::filesystem::status(settings).permissions() & std::filesystem::perms::all) ==
           (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
    const auto saved = root / "app/settings.json";
    auto options = ct::load_settings(saved);
    assert(options.tracking_enabled && options.bindings[ct::BindingAction::Toggle][0] == 0x80);
    assert(options.steam_shortcuts);
    assert(options.smoothing_ms == 20 && options.trackpad_sensitivity_percent == 100);
    assert(options.short_hold_ms == 1000 && options.long_hold_ms == 5000);
    options.brightness = 60;
    options.tracking_enabled = false;
    options.steam_shortcuts = false;
    options.trackpad_sensitivity_percent = 150;
    ct::save_settings(saved, options);
    const auto contents = ct::read_file(saved, 131072);
    auto loaded = ct::load_settings(saved);
    assert(loaded.brightness == 60 && !loaded.tracking_enabled);
    assert(!loaded.steam_shortcuts && loaded.trackpad_sensitivity_percent == 150);
    options.trackpad_sensitivity_percent = 100;
    ct::save_settings(saved, options);
    CHECK_EQ(ct::load_settings(saved).trackpad_sensitivity_percent, 100);
    options.short_hold_ms = 200;
    options.long_hold_ms = 500;
    ct::save_settings(saved, options);
    loaded = ct::load_settings(saved);
    assert(loaded.short_hold_ms == 200 && loaded.long_hold_ms == 500);
    const auto hold_contents = ct::read_file(saved, 131072);
    options.short_hold_ms = 500;
    rejects([&] { ct::save_settings(saved, options); }, "invalid hold durations");
    assert(ct::read_file(saved, 131072) == hold_contents);
    options.short_hold_ms = 250;
    options.long_hold_ms = 1500;
    rejects([&] { ct::save_settings(saved, options); }, "invalid short hold");
    options.short_hold_ms = 500;
    options.long_hold_ms = 1550;
    rejects([&] { ct::save_settings(saved, options); }, "invalid long hold");
    options.short_hold_ms = 500;
    options.long_hold_ms = 1500;
    ct::save_settings(saved, options);
    loaded = ct::load_settings(saved);
    assert(loaded.short_hold_ms == 500 && loaded.long_hold_ms == 1500);
    options.short_hold_ms = 1000;
    options.long_hold_ms = 5000;
    ct::save_settings(saved, options);
    options.trackpad_sensitivity_percent = 150;
    ct::save_settings(saved, options);
    const std::tuple<int ct::Settings::*, int, const char *> invalid[] = {
        {&ct::Settings::trackpad_sensitivity_percent, 205, "invalid trackpad sensitivity"},
        {&ct::Settings::smoothing_ms, 151, "invalid smoothing_ms"},
    };
    for (const auto &[field, value, message] : invalid) {
        auto updated = options;
        updated.*field = value;
        rejects([&] { ct::save_settings(saved, updated); }, message);
        CHECK_EQ(ct::read_file(saved, 131072), contents);
    }
    ct::atomic_write(saved, R"({"brightness":80,"smoothing_ms":40})");
    loaded = ct::load_settings(saved);
    assert(loaded.brightness == 80);
    assert(loaded.steam_shortcuts);
    assert(loaded.smoothing_ms == 40 && loaded.trackpad_sensitivity_percent == 100);
    assert(loaded.short_hold_ms == 1000 && loaded.long_hold_ms == 5000);
    ct::atomic_write(saved, "corrupt settings");
    rejects([&] { ct::load_settings(saved); }, "invalid JSON");
    assert(ct::read_file(saved, 131072) == "corrupt settings");
    ct::atomic_write(saved, std::string(131073, ' '));
    rejects([&] { ct::load_settings(saved); }, "size limit");
    const auto fifo = root / "unexpected-fifo";
    assert(mkfifo(fifo.c_str(), 0600) == 0);
    const auto child = fork();
    assert(child >= 0);
    if (!child) {
        alarm(1);
        rejects([&] { ct::read_file(fifo, 100); }, "regular file");
        _exit(0);
    }
    int child_status = 0;
    assert(waitpid(child, &child_status, 0) == child);
    assert(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
    rejects([&] { ct::read_file(settings, 2); }, "size limit");
    ct::atomic_write(settings, "replacement", 0640);
    assert(ct::read_file(settings, 100) == "replacement");
    std::filesystem::create_directory(root / "occupied");
    CHECK_THROWS(std::exception,
                 ct::atomic_write(root / "occupied", "must not replace a directory"));
    assert(std::filesystem::is_directory(root / "occupied"));
    for (const auto &entry : std::filesystem::recursive_directory_iterator(root))
        assert(entry.path().filename().string().find(".pending-") == std::string::npos);
    rejects([&] { ct::read_file(root, 100); }, "regular file");
    const auto mono = ct::monotonic_time(), raw = ct::raw_time();
    assert(mono > 0 && raw > 0);
    ct::sleep_for(.001);
    assert(ct::monotonic_time() > mono && ct::raw_time() > raw);
    CHECK_THROWS(std::exception, ct::sleep_for(-1));
    rejects([&] { ct::Runtime runtime(false, "/missing/controller-utils-openvr.so"); },
            "unavailable");
    const ct_test::Library fake;
    const auto &library = fake.path;
    auto &state = fake.state();
    const auto reset_address = reinterpret_cast<const void *>(fake.get);
    const auto module = ct::steamvr::Module::loaded(reset_address, library.c_str());
    assert(module.contains(reset_address, 1, true));
    CHECK_THROWS(std::exception,
                 ct::steamvr::Module::loaded(reset_address, "/wrong/fake_openvr.so"));
    state.reset();
    {
        ct::Runtime runtime(false, library);
        assert(state.initialized == 1 && !state.shutdown && state.application_type == 3);
        rejects([&] { runtime.path_handle("/user/head"); }, "FnTable:IVRPaths_002");
        rejects([&] { runtime.path_handle(""); }, "empty");
        runtime.close();
        runtime.close();
        assert(state.shutdown == 1);
        rejects([&] { runtime.head_pose(); }, "closed");
        rejects([&] { runtime.path_handle("/user/head"); }, "closed");
    }
    state.reset();
    {
        ct::Runtime runtime(true, library);
        assert(state.application_type == 2 && runtime.overlay);
    }
    assert(state.initialized == 1 && state.shutdown == 1);
    const std::tuple<bool ct_test::State::*, const char *, unsigned> failures[] = {
        {&ct_test::State::init_failure, "OpenVR background init: 100", 0},
        {&ct_test::State::interface_failure, "IVRSystem_026: 105", 1},
    };
    for (const auto &[field, message, shutdown] : failures) {
        state.reset();
        state.*field = true;
        rejects([&] { ct::Runtime runtime(false, library); }, message);
        state.*field = false;
        CHECK(state.initialized == 1 && state.shutdown == shutdown);
    }
}

TEST(platform_runtime, mappings_keep_paths_from_owned_input) {
    const auto copy = [] {
        auto mappings =
            ct::process_mappings("1000-2000 r-xp 00001000 00:01 123   /file path.so (deleted)\n"
                                 "2000-3000 rw-s 00000000 00:00 0");
        assert(mappings.size() == 2 && mappings[1].path.empty());
        return mappings.front();
    }();
    assert(copy.path == "/file path.so (deleted)" && copy.offset == 4096 && copy.inode == 123);
    assert(copy.contains(0x1fff, 1) && !copy.contains(0x1fff, 2));
}
