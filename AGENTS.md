# AGENTS.md

Controller Utils tracks the 2026 Steam Controller on Steam Frame over Bluetooth using Frame's cameras and the controller's IMU, exposing a native SteamVR driver and dashboard UI.

## Layout

- `src/app/`: lifecycle, settings persistence, runner, host integration, debug logging
- `src/controller/`: Bluetooth HID/GATT transport, report decoding, IMU/IR control
- `src/tracking/`: optical + IMU session, pose/orientation/position filters, calibration
- `src/interaction/`: bindings, gestures, pointer/pose math, sensitivity & angle constants
- `src/steamvr/`: OpenVR runtime, shortcuts, Steam UI filter, touchpad cursor, native gates (`ui_gate.cpp`)
- `src/ui/`: Cairo/OpenGL dashboard overlay, controller model renderer, IPC messages
- `src/platform/`: Linux process/file/socket/JSON/curl helpers
- `driver/`: SteamVR `driver_controllerutils_native.so` (`optical_driver.cpp`, `tracked_input.h`, `tip_cursor.h`)
- `tools/`: Frame camera/input hooks, palm inference, LED tracking worker, ARM64 staging/signing
- `packaging/`: Steam Frame installer (`frame_install.py`), bootstrap, udev/atomic-update policies
- `tests/`: C++ unit/renderer tests, Python packaging/transport/replay tests, JS input-filter tests
- `release.json`: release `version` and monotonically increasing integer `sequence`

## Build & Checks

Match CI (`.github/workflows/checks.yml`):

```sh
make check-format
make -j$(nproc) all build/frame-legacy-launcher build/frame-legacy-cleanup
make check
make -j$(nproc) check-sanitize
```

- `make format` formats Python (`ruff`) and C++/JS (`clang-format`).
- Headset binaries target Linux ARM64; `tools/stage_frame.py --channel stable` enforces `GLIBC <= 2.39`.
- `tools/frame_*.py` and `packaging/frame_install.py` target Python 3.12 (`ruff.toml`).
- Standalone `Makefile` targets (`driver_controllerutils_native.so`, `frame_input_hook.so`, `dashboard_test`, `tracked_input_test`) list header dependencies manually. Update them when adding new headers.

## Code Style & Conventions

- C++17 compiled with `-Wall -Wextra -Werror`. Follow `.clang-format`, `ruff.toml`, and `.editorconfig` (4 spaces, 100-column limit, LF endings).
- Avoid code comments that restate behavior. Only add comments in extreme cases (e.g. non-obvious hardware/BLE quirks, ABI/wire invariants, or SteamVR workarounds).
- Do not use em dashes in UI text, docs, PRs, or comments.
- Validate untrusted or boundary inputs (settings JSON, UI IPC messages, `optical::Packet`, HID reports, binary gate layouts).
- Keep `settings.json` and `ct::optical::Packet` backward-compatible when adding fields (omit default values or fall back to older packet versions where appropriate).
- Do not redistribute Valve fonts or proprietary binaries.

## Commits & Pull Requests

- Use `feat:`, `fix:`, `docs:`, or `chore:` prefixes matching merged history on `main`.
- Keep commit messages to a single summary line with no commit message body.
- Keep PR bodies concise and plain, stating only the changes/fixes without testing or validation jargon.
- Always squash and merge PRs.

## Releases

- Update `version` and increment `sequence` in `release.json`.
- Creating a draft release `v<version>` (optional, for custom notes) and pushing an annotated tag `v<version>` triggers `.github/workflows/publish-frame.yml` to build, sign, and publish the ARM64 packages.
