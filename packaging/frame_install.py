#!/usr/bin/env python3
"""Install a shared-camera package for the active Steam Frame channel."""

import argparse
import errno
import hashlib
import json
import os
import platform
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path, PurePosixPath

if __name__ == "__main__":
    # Interpreter caches are outside the signed package manifest.
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from frame_common import (  # noqa: E402
    BASE,
    CHANNELS,
    GATES,
    HOOK_NAMES,
    atomic_write,
    camera_device_warning,
    file_lock,
    load_debug,
    os_release,
    socket_paths,
    steamos_branch,
    unix_listeners,
)

VR = Path("/opt/steamvr/bin/linuxarm64")
PALM = Path(
    "/opt/steamvr/drivers/cv/resources/minControllerFeatureNNModel/K2V3/"
    "2024-12-13_16-02_StereoSQRT2-half-WithLongSleevesSynthetic_ch199_partial_AU_WU.onnx"
)
DEBUG = None
UNITS = Path.home() / ".local/share/systemd/user"
RULE = Path("/etc/udev/rules.d/70-controller-utils.rules")
KEEP = Path("/etc/atomic-update.conf.d/controller-utils-frame.conf")
DESKTOP = Path.home() / ".local/share/applications/org.controllerutils.frame.desktop"
DATASETS = Path.home() / ".config/openvr/config/cv/xrservice/datasets"
PERSIST = Path("/persist")
LEGACY_OWNER = 0
LEGACY_APP_DIR = Path("/var/lib/controller-utils")
LEGACY_CACHE_DIR = Path("/var/lib/controller-utils-updates")
LEGACY_TRACKING_DIR = Path("/var/lib/controllertracking")
LEGACY_TRACKING_HOME = Path.home() / ".local/share/controllertracking"
LEGACY_MAINTENANCE_SERVICE = Path("/etc/systemd/system/controller-utils-maintenance.service")
LEGACY_MAINTENANCE_LINK = Path(
    "/etc/systemd/system/multi-user.target.wants/controller-utils-maintenance.service"
)
LEGACY_KEEP = Path("/etc/atomic-update.conf.d/controller-utils.conf")
LEGACY_SUDOERS = Path("/etc/sudoers.d/zz-controller-utils-updater")
LEGACY_UPDATER = LEGACY_APP_DIR / "controller-utils-updater"
LEGACY_UNIT = "controller-utils-update.service"
LEGACY_UNIT_TEXT = """[Unit]
Description=Install verified Controller Utils updates
Before=steamvr.service

[Service]
Type=oneshot
ExecStartPre=/usr/bin/sudo -n /var/lib/controller-utils/controller-utils-updater --repair
ExecStart=/usr/bin/sudo -n /var/lib/controller-utils/controller-utils-updater --apply
TimeoutStartSec=180

[Install]
WantedBy=steamvr.service
"""
LEGACY_UNIT_TEXTS = (
    LEGACY_UNIT_TEXT,
    LEGACY_UNIT_TEXT.replace("/var/lib/controller-utils/", "/var/lib/controllertracking/"),
)
LEGACY_MAINTENANCE_SERVICES = tuple(
    (
        f"[Unit]\n"
        f"Description=Restore Controller Utils permissions\n"
        f"After=systemd-udevd.service\n"
        f"Before=user@1000.service\n"
        f"RequiresMountsFor={root} /var/lib/controller-utils-updates\n"
        f"\n"
        f"[Service]\n"
        f"Type=oneshot\n"
        f"ExecStart={root}/controller-utils-updater --repair\n"
        f"TimeoutStartSec=20\n"
        f"UMask=0077\n"
        f"NoNewPrivileges=yes\n"
        f"ProtectHome=yes\n"
        f"PrivateTmp=yes\n"
        f"\n"
        f"[Install]\n"
        f"WantedBy=multi-user.target\n"
    ).encode()
    for root in ("/var/lib/controller-utils", "/var/lib/controllertracking")
)
LEGACY_KEEP_BYTES = (
    b"/etc/atomic-update.conf.d/controller-utils.conf\n"
    b"/etc/sudoers.d/zz-controller-utils-updater\n"
    b"/etc/udev/rules.d/70-controller-utils.rules\n"
    b"/etc/systemd/system/controller-utils-maintenance.service\n"
    b"/etc/systemd/system/multi-user.target.wants/controller-utils-maintenance.service\n"
)
LEGACY_SUDOERS_TEXTS = tuple(
    f"steamos ALL=(root) NOPASSWD: {root}/controller-utils-updater --apply, "
    f"{root}/controller-utils-updater --confirm, "
    f"{root}/controller-utils-updater --repair, "
    f"{root}/controller-utils-updater --repair-status\n"
    f"steamos ALL=(root) NOPASSWD: {root}/controller-utils-helper --private\n"
    for root in ("/var/lib/controller-utils", "/var/lib/controllertracking")
)
LEGACY_SUDOERS_INSPECT = """import errno, os, stat, sys
path, owner = sys.argv[1], int(sys.argv[2])
try:
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
except OSError as error:
    if error.errno == errno.ENOENT:
        sys.exit(2)
    if error.errno == errno.ELOOP:
        sys.exit(3)
    raise
with os.fdopen(fd, "rb") as source:
    info = os.fstat(source.fileno())
    if (
        not stat.S_ISREG(info.st_mode)
        or info.st_uid != owner
        or info.st_mode & 0o022
        or info.st_size > 16384
        or os.path.realpath(path) != path
    ):
        sys.exit(3)
    try:
        sys.stdout.write(source.read().decode("utf-8"))
    except UnicodeDecodeError:
        sys.exit(3)
"""
LEGACY = (
    LEGACY_APP_DIR,
    LEGACY_CACHE_DIR,
    LEGACY_TRACKING_DIR,
    LEGACY_MAINTENANCE_SERVICE,
    LEGACY_MAINTENANCE_LINK,
    LEGACY_KEEP,
)


def command(*args, capture=False, check=True, input=None):
    return subprocess.run(
        args, check=check, text=True, capture_output=capture, timeout=180, input=input
    )


def systemctl(*args, check=True, capture=False):
    return command("systemctl", "--user", *args, check=check, capture=capture)


def verify_package(package):
    record = json.loads((package / "frame-package.json").read_bytes())
    if (
        record["schema"] != 1
        or record["channel"] not in CHANNELS
        or not re.fullmatch(r"[0-9]{8}\.[0-9]+", record["steamos_build"])
    ):
        raise ValueError("Invalid Frame package")
    files = record["files"]
    actual = set()
    for file in package.rglob("*"):
        name = file.relative_to(package).as_posix()
        if file.is_symlink() or not (file.is_file() or file.is_dir()):
            raise ValueError(f"Unexpected package entry {name}")
        if file.is_file() and name != "frame-package.json":
            actual.add(name)
    if actual != set(files):
        raise ValueError("Files do not match the package manifest")
    for name, digest in files.items():
        path = PurePosixPath(name)
        if path.is_absolute() or ".." in path.parts:
            raise ValueError("Invalid package path")
        with (package / name).open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != digest:
                raise ValueError(f"Package checksum failed for {name}")
    return record["channel"], record["steamos_build"]


def calibration(source, package=None):
    choices = (
        BASE / "app-data/camera-calibration.json",
        BASE / "app/optical/camera-calibration.json",
    )
    if source is None:
        source = next((path for path in choices if path.is_file()), None)
    contents = source.read_bytes() if source is not None else None
    if contents is None and package:
        datasets = (
            path.parent
            for path in DATASETS.glob("*.dataset/sensorRigCalibration.json")
            if (path.parent / "snapshots/BeginningSnapshot/cameraMetadata.json").is_file()
            and (path.parent / f"{path.parent.stem}_device_config.json").is_file()
        )
        latest = max(datasets, default=None)
        if latest:
            contents = command(
                sys.executable,
                "-B",
                package / "app/optical/frame_camera_calibration.py",
                latest,
                capture=True,
            ).stdout.encode()
        elif (PERSIST / "xrservice.json").is_file() and (PERSIST / "device_config.json").is_file():
            contents = command(
                sys.executable,
                "-B",
                package / "app/optical/frame_camera_calibration.py",
                "--factory",
                PERSIST,
                capture=True,
            ).stdout.encode()
    if contents is None:
        raise ValueError("Supply this headset's camera calibration with --calibration")
    if not 0 < len(contents) <= 131072:
        raise ValueError("Invalid calibration size")
    value = json.loads(contents)
    cameras = value["rig"]["cameras"]
    if (
        value["version"] != 1
        or not isinstance(value["device"]["device_serial_number"], str)
        or not value["device"]["device_serial_number"]
        or not isinstance(cameras, list)
        or len(cameras) < 4
    ):
        raise ValueError("Invalid Frame camera calibration")
    for name in ("slam_left", "slam_right", "upper_left", "upper_right"):
        serial = value["metadata"]["cameras"][name]["serialNumber"]
        if not serial or not serial.isalnum() or not serial.isupper() and not serial.isdigit():
            raise ValueError(f"Invalid camera serial for {name}")
    return json.dumps(value, separators=(",", ":"), allow_nan=False) + "\n"


def start_service(unit):
    result = systemctl("start", unit, check=False, capture=True)
    deadline = time.monotonic() + 20
    retried_steamvr = False
    while result.returncode and time.monotonic() < deadline:
        state = systemctl("show", unit, "-p", "ActiveState", "--value", capture=True).stdout.strip()
        if state == "active":
            return
        if state == "activating":
            time.sleep(0.2)
            continue
        if result.returncode == 4 and state in ("inactive", "deactivating"):
            # An irreversible stop on a dependency can still block this start.
            time.sleep(0.2)
        elif (
            unit == "steamvr.service"
            and result.returncode == 1
            and state in ("inactive", "failed")
            and not retried_steamvr
        ):
            # Gamescope can fail to reacquire the seat immediately after shutdown.
            retried_steamvr = True
            time.sleep(2)
        else:
            break
        result = systemctl("start", unit, check=False, capture=True)
    if result.returncode:
        if result.stderr:
            print(result.stderr.rstrip(), file=sys.stderr)
        result.check_returncode()


def start_services():
    start_service("steamvr.service")
    systemctl("reset-failed", "steam.service", check=False)
    start_service("steam.service")


def stop_services(*, check=True):
    # Steam wants SteamVR and can queue a competing start during shutdown.
    systemctl(
        "--job-mode=replace-irreversibly",
        "stop",
        "steam.service",
        "steamvr.service",
        "gamescope-session.service",
        check=check,
    )


def ready(required_gates):
    sockets = socket_paths()
    expected = {sockets[name] for name in ("optical", *required_gates)}
    if warning := camera_device_warning():
        # XRService can abort before creating its socket when the kernel has no camera devices.
        print(warning, file=sys.stderr, flush=True)
        if DEBUG:
            DEBUG["record"]("Setup: " + warning)
    else:
        expected.add(sockets["camera"])
    deadline = time.monotonic() + 90
    listening = set()
    while time.monotonic() < deadline:
        listening = unix_listeners()
        if expected <= listening:
            return
        time.sleep(0.2)
    if DEBUG:
        DEBUG["record"](
            "Setup timed out waiting for "
            + " ".join(
                sorted(
                    "camera" if name.startswith("/") else name.split(".")[1]
                    for name in expected - listening
                )
            )
        )
    raise RuntimeError("SteamVR did not start all Controller Utils connections")


def read_legacy_bytes(path, info):
    if (
        not stat.S_ISREG(info.st_mode)
        or info.st_uid != LEGACY_OWNER
        or info.st_mode & 0o022
        or info.st_size > 16384
        or path.resolve() != path
    ):
        return None
    try:
        return path.read_bytes()
    except OSError:
        return None


def validate_legacy_remnants(present):
    tracking_app = LEGACY_TRACKING_HOME / "app"
    if LEGACY_TRACKING_DIR in present and (tracking_app.exists() or tracking_app.is_symlink()):
        raise ValueError(
            f"Uninstall the previous version first: {LEGACY_TRACKING_HOME / 'app/uninstall.sh'}"
        )
    for path in present:
        info = os.lstat(path)
        if path in (LEGACY_APP_DIR, LEGACY_CACHE_DIR, LEGACY_TRACKING_DIR):
            valid = (
                stat.S_ISDIR(info.st_mode)
                and info.st_uid == LEGACY_OWNER
                and not (info.st_mode & 0o022)
                and path.resolve() == path
            )
        elif path == LEGACY_MAINTENANCE_SERVICE:
            valid = read_legacy_bytes(path, info) in LEGACY_MAINTENANCE_SERVICES
        elif path == LEGACY_MAINTENANCE_LINK:
            valid = (
                stat.S_ISLNK(info.st_mode)
                and info.st_uid == LEGACY_OWNER
                and path.parent.resolve() == path.parent
                and os.readlink(path)
                in ("../controller-utils-maintenance.service", str(LEGACY_MAINTENANCE_SERVICE))
            )
        elif path == LEGACY_KEEP:
            valid = read_legacy_bytes(path, info) == LEGACY_KEEP_BYTES
        else:
            raise ValueError(
                f"The original Controller Utils uninstaller is missing (found {path})."
            )
        if not valid:
            raise ValueError(
                f"The original Controller Utils uninstaller is missing and {path} requires review."
            )
    return present


def legacy_installation():
    present = [item for item in LEGACY if item.exists() or item.is_symlink()]
    if not present:
        return False
    try:
        updater_info = os.lstat(LEGACY_UPDATER)
    except (FileNotFoundError, NotADirectoryError):
        updater_info = None
    except PermissionError:
        raise ValueError(
            f"The original Controller Utils uninstaller is unreadable at {LEGACY_UPDATER}."
        ) from None
    if updater_info is not None:
        if not stat.S_ISREG(updater_info.st_mode) or LEGACY_UPDATER.resolve() != LEGACY_UPDATER:
            raise ValueError("The original Controller Utils uninstaller is missing.")
        if updater_info.st_uid != LEGACY_OWNER or updater_info.st_mode & 0o022:
            raise ValueError("The original Controller Utils uninstaller is not root-owned.")
        return True
    return validate_legacy_remnants(present)


def inspect_legacy_sudoers():
    result = command(
        "sudo",
        sys.executable,
        "-I",
        "-B",
        "-c",
        LEGACY_SUDOERS_INSPECT,
        str(LEGACY_SUDOERS),
        str(LEGACY_OWNER),
        check=False,
        capture=True,
    )
    if result.returncode == 2:
        return False
    if result.returncode == 3:
        raise ValueError(
            f"The original Controller Utils uninstaller is missing and {LEGACY_SUDOERS} requires review."
        )
    result.check_returncode()
    if result.stdout not in LEGACY_SUDOERS_TEXTS:
        raise ValueError(
            f"The original Controller Utils uninstaller is missing and {LEGACY_SUDOERS} requires review."
        )
    return True


def retire_legacy_remnants(remnants, remove_sudoers, receipt):
    files = [
        path
        for path in remnants
        if path in (LEGACY_MAINTENANCE_LINK, LEGACY_MAINTENANCE_SERVICE, LEGACY_KEEP)
    ]
    if remove_sudoers:
        files.append(LEGACY_SUDOERS)
    dirs = [
        path for path in remnants if path in (LEGACY_APP_DIR, LEGACY_CACHE_DIR, LEGACY_TRACKING_DIR)
    ]
    if files:
        command("sudo", "rm", "-f", "--", *files)
    if dirs:
        command("sudo", "rm", "-rf", "--", *dirs)
    if LEGACY_MAINTENANCE_SERVICE in files or LEGACY_MAINTENANCE_LINK in files:
        command("sudo", "systemctl", "daemon-reload")
    if RULE.exists():
        owned = set(json.loads(receipt.read_text())) if receipt.is_file() else set()
        if RULE.name not in owned:
            atomic_write(receipt, json.dumps(sorted(owned | {RULE.name})), 0o600)


def retire_legacy(sources, receipt, required_gates):
    stop_services()
    try:
        command("sudo", str(LEGACY_UPDATER), "--uninstall")
        if not policy_present(RULE, sources[RULE]):
            command("sudo", "install", "-m", "0644", sources[RULE], RULE)
            reload_rules()
            owned = set(json.loads(receipt.read_text())) if receipt.is_file() else set()
            atomic_write(receipt, json.dumps(sorted(owned | {RULE.name})), 0o600)
    finally:
        start_services()
    ready(required_gates)


def validate_calibration(package, camera_config):
    command(
        package / "app/optical/frame_optical_worker",
        "--check-calibration",
        "-",
        input=camera_config,
    )


def policy_sources(package):
    return {path: package / path.name for path in (RULE, KEEP)}


def policy_present(path, source):
    if path.is_symlink() or (path.exists() and path.read_bytes() != source.read_bytes()):
        raise ValueError(f"Existing policy differs from the package at {path}")
    return path.exists()


def reload_rules():
    command("sudo", "udevadm", "control", "--reload-rules")
    command("sudo", "udevadm", "trigger", "--subsystem-match=hidraw")


def remove_policies(paths):
    if paths:
        command("sudo", "rm", "-f", "--", *paths)
        if RULE in paths:
            reload_rules()


def service_files():
    data = BASE / "app-data"
    camera_env = data / "camera-hook.env"
    merged_env = data / "camera-hook-merged.env"
    input_env = data / "input-hook.env"
    prepare = "controller-utils-camera-environment.service"
    helper = BASE / "app/frame_camera_environment.py"
    return (
        camera_env,
        merged_env,
        input_env,
        {
            UNITS / "steamvr.service.d/90-controller-utils-camera.conf": (
                f"[Unit]\nWants={prepare}\nAfter={prepare}\n"
                f"[Service]\nEnvironmentFile=-{camera_env}\nEnvironmentFile=-{merged_env}\n"
            ),
            UNITS / prepare: (
                "[Unit]\nDescription=Prepare Controller Utils camera environment\n"
                "PartOf=steamvr.service\nStartLimitIntervalSec=0\n"
                "[Service]\nType=oneshot\nUnsetEnvironment=LD_PRELOAD\n"
                f'ExecStartPre=/usr/bin/rm -f -- "{merged_env}"\n'
                f'ExecStart=/usr/bin/python3 -I -B "{helper}"\n'
            ),
            UNITS
            / "steam.service.d/90-controller-utils-input.conf": f"[Service]\nEnvironmentFile=-{input_env}\n",
        },
    )


def setup_lock(data):
    return file_lock(
        data / "frame-install.lock",
        "Another Controller Utils setup is running. Wait for it to finish before trying again.",
    )


@contextmanager
def rollback_step():
    try:
        yield
    except BaseException as error:
        print(f"Controller Utils rollback: {error}", file=sys.stderr)


class BackupTransaction:
    def __init__(self, base):
        self.directory = Path(tempfile.mkdtemp(prefix="previous-frame-", dir=base))
        self.saved = {}

    @staticmethod
    def move_path(source, target):
        try:
            os.replace(source, target)
        except OSError as error:
            if error.errno != errno.EXDEV or source.is_dir() and not source.is_symlink():
                raise
            with tempfile.TemporaryDirectory(dir=target.parent) as temp:
                staged = Path(temp) / "file"
                shutil.copy2(source, staged, follow_symlinks=False)
                os.replace(staged, target)
            source.unlink()

    def save(self, path, *, move=False):
        saved = self.directory / f"{len(self.saved)}-{path.name}"
        if path.exists() or path.is_symlink():
            if move:
                self.move_path(path, saved)
            else:
                shutil.copy2(path, saved)
        elif move:
            return False
        self.saved[path] = saved
        return True

    def rollback(self):
        for path, saved in reversed(self.saved.items()):
            with rollback_step():
                if saved.exists() or saved.is_symlink():
                    self.move_path(saved, path)
                else:
                    path.unlink(missing_ok=True)

    def prune(self):
        for previous in self.directory.parent.glob("previous-frame-*"):
            if previous != self.directory and not previous.is_symlink() and previous.is_dir():
                try:
                    shutil.rmtree(previous)
                except OSError as error:
                    print(f"Could not remove old Controller Utils backup: {error}", file=sys.stderr)


def install(package, camera_config, unattended=False, required_gates=GATES):
    data, app = BASE / "app-data", BASE / "app"
    data.mkdir(parents=True, exist_ok=True, mode=0o700)
    with setup_lock(data):
        validate_calibration(package, camera_config)
        sources = policy_sources(package)
        legacy = legacy_installation()
        missing = [path for path, source in sources.items() if not policy_present(path, source)]
        if unattended and (legacy or missing):
            raise ValueError("This upgrade needs administrator authorization. Run install.py.")
        if legacy or missing:
            command("sudo", "-v")
        legacy_sudoers = inspect_legacy_sudoers() if isinstance(legacy, list) else False
        driver = BASE / "native-driver"
        if (driver.exists() or driver.is_symlink()) and (
            not driver.is_symlink() or os.readlink(driver) != "app/native-driver"
        ):
            raise ValueError("Existing driver path belongs to another installation")
        if app.is_symlink():
            raise ValueError("Existing app directory is a symlink")
        launcher = BASE / "controller-utils"
        config = data / "camera-calibration.json"
        camera_env, merged_env, input_env, drop_ins = service_files()
        receipt = data / "frame-policies.json"
        owned = set(json.loads(receipt.read_text())) if receipt.is_file() else set()
        managed = {launcher, config, camera_env, merged_env, input_env, DESKTOP, receipt, *drop_ins}
        for item in managed:
            if item.is_symlink() or (item.exists() and not item.is_file()):
                raise ValueError(f"Unsafe setup path {item}")
        transaction = BackupTransaction(BASE)
        backup = transaction.directory
        stage = backup / "replacement"
        shutil.copytree(package / "app", stage)
        for item in sorted(managed):
            transaction.save(item)
        legacy_enabled = (
            systemctl("is-enabled", "--quiet", LEGACY_UNIT, check=False).returncode == 0
        )
        stopped = installed = driver_created = False
        created_policies = []
        try:
            if legacy_enabled:
                systemctl("disable", LEGACY_UNIT)
            stop_services()
            stopped = True
            moved = transaction.save(app, move=True)
            stage.rename(app)
            installed = True
            shutil.copy2(package / "controller-utils", backup / "launcher-next")
            os.replace(backup / "launcher-next", launcher)
            atomic_write(config, camera_config, 0o600)
            camera_hook, input_hook = (app / "optical" / name for name in HOOK_NAMES)
            atomic_write(
                camera_env,
                f"LD_PRELOAD={camera_hook}:{input_hook}\n"
                f"CONTROLLER_UTILS_CAMERA_CALIBRATION={config}\n",
                0o600,
            )
            merged_env.unlink(missing_ok=True)
            atomic_write(input_env, f"LD_PRELOAD={input_hook}\n", 0o600)
            for path, contents in drop_ins.items():
                atomic_write(path, contents, 0o644)
            if not driver.is_symlink():
                driver.symlink_to("app/native-driver", target_is_directory=True)
                driver_created = True
            command(VR / "vrpathreg", "adddriver", driver)
            command(app / "controller-utils", "--prepare-registration")
            systemctl("daemon-reload")
            start_services()
            ready(required_gates)
            for path in missing:
                command("sudo", "install", "-m", "0644", sources[path], path)
                created_policies.append(path)
            if RULE in created_policies:
                reload_rules()
            if created_policies:
                atomic_write(
                    receipt,
                    json.dumps(sorted(owned | {path.name for path in created_policies})),
                    0o600,
                )
            if not moved:
                command(app / "controller-utils", "--register")
        except BaseException:
            with rollback_step():
                stop_services(check=False)
            if installed:
                with rollback_step():
                    app.rename(backup / "failed")
            if driver_created:
                with rollback_step():
                    command(VR / "vrpathreg", "removedriver", driver, check=False)
                    driver.unlink()
            if stopped:
                transaction.rollback()
            if legacy_enabled:
                with rollback_step():
                    systemctl("enable", LEGACY_UNIT, check=False)
            with rollback_step():
                systemctl("daemon-reload")
            with rollback_step():
                remove_policies(created_policies)
            with rollback_step():
                start_services()
            raise
        if legacy is True:
            retire_legacy(sources, receipt, required_gates)
        elif legacy:
            retire_legacy_remnants(legacy, legacy_sudoers, receipt)
        old_unit = UNITS / LEGACY_UNIT
        if (
            not old_unit.is_symlink()
            and old_unit.is_file()
            and old_unit.read_text() in LEGACY_UNIT_TEXTS
        ):
            old_unit.unlink()
            systemctl("daemon-reload")
        transaction.prune()
    print(f"Controller Utils installed. Previous files are in {backup}.")


def uninstall(package):
    data, app = BASE / "app-data", BASE / "app"
    driver, launcher = BASE / "native-driver", BASE / "controller-utils"
    camera_env, merged_env, input_env, drop_ins = service_files()
    with setup_lock(data):
        if (
            not app.is_dir()
            or app.is_symlink()
            or not driver.is_symlink()
            or os.readlink(driver) != "app/native-driver"
            or launcher.is_symlink()
            or launcher.read_bytes() != (package / launcher.name).read_bytes()
        ):
            raise ValueError("Use the package matching the installed Controller Utils build")
        receipt = data / "frame-policies.json"
        owned = set(json.loads(receipt.read_text())) if receipt.is_file() else set()
        sources = policy_sources(package)
        paths = [
            path
            for path, source in sources.items()
            if path.name in owned and policy_present(path, source)
        ]
        for drop, contents in drop_ins.items():
            if drop.is_symlink() or (drop.exists() and drop.read_text() != contents):
                raise ValueError(f"Existing Steam service configuration differs at {drop}")
        if paths:
            command("sudo", "-v")
        transaction = BackupTransaction(BASE)
        files = (app, launcher, camera_env, merged_env, input_env, receipt, *drop_ins)
        driver_removed = unregistered = False
        policies_to_restore = ()
        try:
            command(app / "controller-utils", "--unregister")
            unregistered = True
            stop_services()
            policies_to_restore = paths
            remove_policies(paths)
            command(VR / "vrpathreg", "removedriver", driver)
            driver_removed = True
            driver.unlink()
            for path in files:
                transaction.save(path, move=True)
            systemctl("daemon-reload")
            start_services()
        except BaseException:
            if unregistered:
                with rollback_step():
                    stop_services(check=False)
                transaction.rollback()
                if driver_removed:
                    with rollback_step():
                        if not driver.is_symlink():
                            driver.symlink_to("app/native-driver", target_is_directory=True)
                        command(VR / "vrpathreg", "adddriver", driver)
                for path in policies_to_restore:
                    with rollback_step():
                        if not policy_present(path, sources[path]):
                            command("sudo", "install", "-m", "0644", sources[path], path)
                if RULE in policies_to_restore:
                    with rollback_step():
                        reload_rules()
                with rollback_step():
                    systemctl("daemon-reload")
                with rollback_step():
                    start_services()
                with rollback_step():
                    command(app / "controller-utils", "--register")
            raise
        transaction.prune()
    print(f"Controller Utils was removed. Settings and calibration remain in {data}.")


def confirm_untested_channel(branch, check):
    if not sys.stdin.isatty():
        raise ValueError("Setup on an untested SteamOS channel requires an interactive terminal")
    warning = f"SteamOS {branch.capitalize()} is untested and unsupported. Controller Utils may not work.\n"
    if not check:
        warning += "Steam and SteamVR will restart.\n"
    with open("/dev/tty", "r+b", buffering=0) as terminal:
        terminal.write((warning + "Continue? [y/N] ").encode())
        return terminal.readline().strip().lower() in (b"y", b"yes")


def main():
    global DEBUG
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibration", type=Path)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--check", action="store_true", help="Check the Frame without installing")
    action.add_argument("--uninstall", action="store_true", help="Remove Controller Utils")
    action.add_argument("--unattended", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--expect-branch", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if os.geteuid() == 0:
        raise ValueError("Run this installer as the Steam Frame user")
    package = Path(__file__).resolve().parent
    channel, build_id = verify_package(package)
    if (BASE / "app-data/debug-capture.json").is_file():
        DEBUG = load_debug(package / "app")
        mode = "check" if args.check else "uninstall" if args.uninstall else "install"
        DEBUG["record"](f"Setup {mode} started package_channel={channel} package_build={build_id}")
    variant = command("atomupd-manager", "tracked-variant", capture=True).stdout.strip()
    if platform.machine() != "aarch64" or variant != "vr":
        raise ValueError(f"This package requires Steam Frame's {channel} channel")
    branch = steamos_branch() if not args.uninstall or args.expect_branch is not None else None
    if args.expect_branch is not None and (args.expect_branch != branch or branch in CHANNELS):
        raise ValueError("The SteamOS channel changed during setup. Run the installer again.")
    if args.uninstall:
        uninstall(package)
        if DEBUG:
            DEBUG["record"]("Uninstall finished")
        return
    if branch in CHANNELS:
        if branch != channel:
            raise ValueError(f"This package requires Steam Frame's {channel} channel")
    else:
        if channel != "beta":
            raise ValueError(
                "Setup on an untested SteamOS channel requires the SteamOS Beta package"
            )
        if args.unattended:
            raise ValueError("Setup on an untested SteamOS channel requires interactive consent")
        if not confirm_untested_channel(branch, args.check):
            print("Setup cancelled.")
            return
    installed = os_release()
    if installed.get("BUILD_ID") != build_id:
        print(
            f"Package tested on SteamOS {build_id}. Running {installed.get('BUILD_ID', 'unknown')}."
        )
    camera_config = calibration(args.calibration, package)
    if DEBUG:
        DEBUG["record"]("Setup loaded camera calibration")
    if args.check:
        validate_calibration(package, camera_config)
    compatibility = command(package / "frame-compatibility", check=False)
    gates = {0: GATES, 3: ("beam",), 4: ("input",), 5: ()}.get(compatibility.returncode)
    if gates is None:
        compatibility.check_returncode()
    if DEBUG:
        if "input" not in gates:
            DEBUG["record"]("Steam menu input will use the controller's Bluetooth stream")
        if "beam" not in gates:
            DEBUG["record"]("Setup using the SteamVR cursor for the right touchpad")
    subprocess.run(
        [package / "app/optical/frame_palm_inference", PALM],
        stdin=subprocess.DEVNULL,
        check=True,
        timeout=30,
    )
    if DEBUG:
        DEBUG["record"]("Setup loaded CPU palm model")
    if args.check:
        print(f"Frame {branch} package preflight passed")
    else:
        install(package, camera_config, args.unattended, gates)
    if DEBUG:
        DEBUG["record"]("Setup finished")


if __name__ == "__main__":
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    try:
        main()
    except (OSError, ValueError, RuntimeError, KeyError, subprocess.SubprocessError) as error:
        if DEBUG:
            DEBUG["failure"]("Setup", error)
        sys.exit(str(error))
