CXX ?= g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -isystem third_party/openvr -Isrc -Ibuild
ARCH := $(if $(filter aarch64,$(shell uname -m)),linuxarm64,linux64)
RUFF ?= ruff
CLANG_FORMAT ?= clang-format
FORMAT_SOURCES := $(wildcard driver/*.cpp driver/*.h tools/*.cpp tools/*.h src/*/*.js tests/*.cpp tests/*.h tests/*.js src/*/*.cpp src/*/*.h src/*/*/*.cpp src/*/*/*.h)
UI_CPP := $(filter-out src/ui/messages.cpp src/ui/mesh.cpp,$(wildcard src/ui/*.cpp))
CORE := $(filter-out src/app/main.cpp src/app/launch_main.cpp $(UI_CPP),$(wildcard src/*/*.cpp src/platform/linux/*.cpp))
UI_TESTS := button_glyphs dashboard touchpad_glow ui_renderer
UI_SOURCES := $(UI_CPP) $(addprefix tests/,$(addsuffix _test.cpp,$(UI_TESTS)))
UNIT_SOURCES := $(filter-out $(UI_SOURCES),$(wildcard tests/*_test.cpp))
TEST_MAIN := tests/test_main.cpp
HOOK_CORE := src/steamvr/ui_gate.cpp src/platform/linux/files.cpp src/platform/linux/process.cpp src/platform/linux/resource.cpp
OPTICAL_CORE := tools/frame_optical_core.cpp
OPTICAL_SOURCES := $(OPTICAL_CORE) tools/frame_optical_worker.cpp src/platform/json.cpp src/platform/linux/resource.cpp src/platform/linux/files.cpp
FRAME_SOURCES := $(OPTICAL_CORE) tools/frame_optical_worker.cpp driver/optical_driver.cpp tools/frame_camera_hook.cpp tools/frame_input_hook.cpp tools/frame_compatibility.cpp tools/frame_palm_inference.cpp
NATIVE_OBJECTS := $(addprefix build/native/,$(CORE:.cpp=.o) $(UI_SOURCES:.cpp=.o) $(UNIT_SOURCES:.cpp=.o) $(FRAME_SOURCES:.cpp=.o) $(TEST_MAIN:.cpp=.o) tests/fake_openvr_library.o src/app/main.o src/app/launch_main.o)
SANITIZE_OBJECTS := $(addprefix build/sanitize/,tools/frame_optical_worker.o $(OPTICAL_CORE:.cpp=.o) $(CORE:.cpp=.o) $(UI_SOURCES:.cpp=.o) $(UNIT_SOURCES:.cpp=.o) $(TEST_MAIN:.cpp=.o) tests/fake_openvr_library.o)

ifneq ($(strip $(filter-out format check-format clean check-js,$(or $(MAKECMDGOALS),all))),)
CORE_PACKAGES := libcrypto libsystemd
UI_PACKAGES := egl gl cairo fontconfig
CORE_CFLAGS := $(shell pkg-config --cflags json-c $(CORE_PACKAGES))
JSON_LIBS := $(shell pkg-config --libs json-c)
CORE_LIBS := $(JSON_LIBS) $(shell pkg-config --libs $(CORE_PACKAGES)) -ldl -pthread
UI_CFLAGS := $(shell pkg-config --cflags $(UI_PACKAGES))
UI_LIBS := $(shell pkg-config --libs $(UI_PACKAGES))
endif

SANITIZE_FLAGS := -O1 -g1 -gz=zlib -fsanitize=address,undefined -fno-omit-frame-pointer
SANITIZE_ENV := ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
MESA_ENV := __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json __GLX_VENDOR_LIBRARY_NAME=mesa LIBGL_ALWAYS_SOFTWARE=1
WRAP := -Wl,--wrap=connect,--wrap=clock_gettime

.DELETE_ON_ERROR:
.PHONY: all check check-unit check-ui check-python check-js check-sanitize driver native-driver format check-format frame-optical clean
all: assets/controller.buttons native-driver build/controller-utils build/frame-launcher build/optical/frame_camera_hook.so build/optical/frame_input_hook.so build/optical/frame_optical_worker

check: check-unit check-ui check-python check-js

check-unit: build/unit_tests
	./build/unit_tests

check-ui: build/ui_tests
	$(MESA_ENV) ./build/ui_tests

check-python: build/controller-utils
	python3 -m unittest discover -s tests -v

check-js:
	node tests/steam_input_filter_test.js

check-sanitize: build/sanitize/unit_tests build/sanitize/ui_tests
	$(SANITIZE_ENV) ./build/sanitize/unit_tests
	$(MESA_ENV) $(SANITIZE_ENV) ./build/sanitize/ui_tests

format:
	$(RUFF) check --fix tools tests packaging
	$(RUFF) format tools tests packaging
	$(CLANG_FORMAT) -i $(FORMAT_SOURCES)

check-format:
	$(RUFF) check tools tests packaging
	$(RUFF) format --check tools tests packaging
	$(CLANG_FORMAT) --dry-run --Werror $(FORMAT_SOURCES)

clean:
	rm -rf build

build/native/%.o: %.cpp Makefile
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(CORE_CFLAGS) $(EXTRA_CXXFLAGS) -pthread -MMD -MP -c $< -o $@

build/sanitize/%.o: %.cpp Makefile
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(CORE_CFLAGS) $(EXTRA_CXXFLAGS) -pthread -MMD -MP -c $< -o $@

$(addprefix build/native/,$(OPTICAL_CORE:.cpp=.o)) $(addprefix build/sanitize/,$(OPTICAL_CORE:.cpp=.o)): private EXTRA_CXXFLAGS += -ffp-contract=off
$(SANITIZE_OBJECTS): private EXTRA_CXXFLAGS += $(SANITIZE_FLAGS)
$(addprefix build/native/,$(UI_SOURCES:.cpp=.o)) $(addprefix build/sanitize/,$(UI_SOURCES:.cpp=.o)): private EXTRA_CXXFLAGS += $(UI_CFLAGS)
$(addprefix build/native/,$(HOOK_CORE:.cpp=.o) driver/optical_driver.o tools/frame_camera_hook.o tools/frame_input_hook.o): private EXTRA_CXXFLAGS += -fPIC -fvisibility=hidden
build/native/tests/fake_openvr_library.o build/sanitize/tests/fake_openvr_library.o: private EXTRA_CXXFLAGS += -fPIC
$(addprefix build/native/tests/,fake_openvr_library.o registration_test.o dashboard_test.o touchpad_cursor_test.o native_host_test.o platform_runtime_test.o ui_renderer_test.o) $(addprefix build/sanitize/tests/,fake_openvr_library.o registration_test.o dashboard_test.o touchpad_cursor_test.o native_host_test.o platform_runtime_test.o ui_renderer_test.o): private EXTRA_CXXFLAGS += -Wno-unused-parameter

build/native/src/steamvr/steam_ui_transport.o build/sanitize/src/steamvr/steam_ui_transport.o: build/input_filter_js.h

-include $(NATIVE_OBJECTS:.o=.d) $(SANITIZE_OBJECTS:.o=.d)

build/native/libcontroller_utils.a: $(addprefix build/native/,$(CORE:.cpp=.o))
build/sanitize/libcontroller_utils.a: $(addprefix build/sanitize/,$(CORE:.cpp=.o))
build/native/libcontroller_utils.a build/sanitize/libcontroller_utils.a:
	rm -f $@
	$(AR) rcsT $@ $^

build/controller-utils: build/native/src/app/main.o $(addprefix build/native/,$(UI_CPP:.cpp=.o)) build/native/libcontroller_utils.a
	$(CXX) $(LDFLAGS) $^ -o $@ $(CORE_LIBS) $(UI_LIBS)

build/frame-launcher: build/native/src/app/launch_main.o
	$(CXX) $(LDFLAGS) $^ -o $@

build/fake_openvr.so: build/native/tests/fake_openvr_library.o
build/sanitize/fake_openvr.so: build/sanitize/tests/fake_openvr_library.o
build/fake_openvr.so build/sanitize/fake_openvr.so:
	$(CXX) $(LDFLAGS) $(LINK_FLAGS) -shared $^ -o $@

build/unit_tests: $(addprefix build/native/,$(TEST_MAIN:.cpp=.o) $(UNIT_SOURCES:.cpp=.o) $(OPTICAL_CORE:.cpp=.o)) build/native/libcontroller_utils.a | build/fake_openvr.so build/optical/frame_optical_worker
build/sanitize/unit_tests: $(addprefix build/sanitize/,$(TEST_MAIN:.cpp=.o) $(UNIT_SOURCES:.cpp=.o) $(OPTICAL_CORE:.cpp=.o)) build/sanitize/libcontroller_utils.a | build/sanitize/fake_openvr.so build/sanitize/optical/frame_optical_worker
build/unit_tests build/sanitize/unit_tests:
	$(CXX) $(LDFLAGS) $(LINK_FLAGS) $(WRAP) $^ -o $@ $(CORE_LIBS)

build/ui_tests: $(addprefix build/native/,$(TEST_MAIN:.cpp=.o) $(UI_SOURCES:.cpp=.o)) build/native/libcontroller_utils.a | build/fake_openvr.so assets/controller.buttons
build/sanitize/ui_tests: $(addprefix build/sanitize/,$(TEST_MAIN:.cpp=.o) $(UI_SOURCES:.cpp=.o)) build/sanitize/libcontroller_utils.a | build/sanitize/fake_openvr.so assets/controller.buttons
build/ui_tests build/sanitize/ui_tests:
	$(CXX) $(LDFLAGS) $(LINK_FLAGS) $^ -o $@ $(CORE_LIBS) $(UI_LIBS)

build/sanitize/unit_tests build/sanitize/ui_tests build/sanitize/fake_openvr.so build/sanitize/optical/frame_optical_worker: private LINK_FLAGS := $(SANITIZE_FLAGS) -Wl,--compress-debug-sections=zlib

assets/controller.buttons: tools/prepare_buttons.py assets/controller.stl assets/controller.surface.json
	python3 tools/prepare_buttons.py

driver: native-driver

build/input_filter_js.h: src/steamvr/input_filter.js
	@mkdir -p build
	python3 -c 'import json,pathlib; pathlib.Path("$@").write_text("static constexpr char input_filter_source[] = " + json.dumps(pathlib.Path("$<").read_text()) + ";\n")'

native-driver: build/native-driver/bin/$(ARCH)/driver_controllerutils_native.so build/native-driver/driver.vrdrivermanifest build/native-driver/resources/input/sc26_profile.json build/native-driver/resources/input/vrcompositor_bindings_sc26.json build/native-driver/resources/rendermodels/sc26_input/sc26_input.obj

build/native-driver/bin/$(ARCH)/driver_controllerutils_native.so: build/native/driver/optical_driver.o
	mkdir -p $(@D)
	$(CXX) $(LDFLAGS) -shared $^ -o $@

build/native-driver/driver.vrdrivermanifest: driver/native-driver.vrdrivermanifest
	mkdir -p $(@D)
	cp $< $@

build/native-driver/resources/input/%.json: driver/resources/input/%.json
	mkdir -p $(@D)
	cp $< $@

build/native-driver/resources/rendermodels/sc26_input/sc26_input.obj: driver/resources/rendermodels/sc26_input/sc26_input.obj
	mkdir -p $(@D)
	cp $< $@

build/frame-sdk: tools/frame_sdk.py
	@mkdir -p $(@D)
	@set -e; temp=$@.$$$$; trap 'rm -rf "$$temp"' EXIT; \
		python3 $< "$$temp"; rm -rf $@; mv "$$temp" $@

build/native/tools/frame_palm_inference.o: private EXTRA_CXXFLAGS += -Ibuild/frame-sdk
build/native/tools/frame_palm_inference.o: build/frame-sdk

build/optical/frame_optical_worker: $(addprefix build/native/,$(OPTICAL_SOURCES:.cpp=.o))
build/sanitize/optical/frame_optical_worker: $(addprefix build/sanitize/,$(OPTICAL_SOURCES:.cpp=.o))
build/optical/frame_optical_worker build/sanitize/optical/frame_optical_worker:
	@mkdir -p $(@D)
	$(CXX) $(LDFLAGS) $(LINK_FLAGS) $^ $(JSON_LIBS) -lcrypto -pthread -o $@

build/optical/frame_palm_inference: build/native/tools/frame_palm_inference.o
	mkdir -p $(@D)
	$(CXX) $(LDFLAGS) $^ -ldl -o $@

build/optical/frame_camera_hook.so: build/native/tools/frame_camera_hook.o
	mkdir -p $(@D)
	$(CXX) $(LDFLAGS) -shared $^ -o $@ $(JSON_LIBS) -ldl -pthread

build/optical/frame_input_hook.so: build/native/tools/frame_input_hook.o $(addprefix build/native/,$(HOOK_CORE:.cpp=.o))
	mkdir -p $(@D)
	$(CXX) $(LDFLAGS) -shared -Wl,--no-undefined $^ -o $@ -lcrypto -pthread

build/optical/%.py: tools/%.py
	install -Dm644 $< $@

frame-optical: all build/frame-compatibility build/optical/frame_palm_inference $(addprefix build/optical/,frame_camera_calibration.py frame_debug.py)

build/frame-compatibility: build/native/tools/frame_compatibility.o $(addprefix build/native/,$(HOOK_CORE:.cpp=.o))
	$(CXX) $(LDFLAGS) $^ -o $@ -lcrypto
