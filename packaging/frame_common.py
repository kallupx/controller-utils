"""Shared setup and diagnostics helpers for the Frame package."""

import fcntl
import os
import platform
import re
import runpy
import subprocess
import tempfile
from contextlib import contextmanager
from pathlib import Path

BASE = Path.home() / ".local/share/controller-utils"
CHANNELS = ("stable", "beta")
HOOK_NAMES = ("frame_camera_hook.so", "frame_input_hook.so")
GATES = ("input", "beam")


def atomic_write(path, content, mode=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
        dir=path.parent, mode="w", encoding="utf-8", delete=False
    ) as out:
        temporary = Path(out.name)
        try:
            out.write(content)
            out.flush()
            if mode is not None:
                os.fchmod(out.fileno(), mode)
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


@contextmanager
def file_lock(path, busy_message):
    with path.open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError(busy_message) from None
        yield


def os_release():
    try:
        return platform.freedesktop_os_release()
    except OSError:
        return {}


def steamos_branch(*, timeout=10):
    branch = subprocess.check_output(
        ["/usr/bin/atomupd-manager", "tracked-branch"],
        text=True,
        stderr=subprocess.DEVNULL,
        timeout=timeout,
    ).strip()
    if not re.fullmatch(r"[a-z][a-z0-9._-]{0,63}", branch):
        raise ValueError("Could not identify the SteamOS channel")
    return branch


def socket_paths():
    uid = os.getuid()
    runtime = Path(os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{uid}"))
    return {
        **{name: f"@controller-utils.{name}.v1.{uid}" for name in ("optical", *GATES)},
        "camera": str(runtime / "controller-utils-camera.sock"),
    }


def unix_listeners():
    return {
        parts[7]
        for line in Path("/proc/net/unix").read_text().splitlines()
        if len(parts := line.split(maxsplit=7)) == 8 and parts[3] == "00010000"
    }


def camera_device_warning():
    devices = Path("/sys/class/video4linux")
    if devices.is_dir() and not any(devices.glob("v4l-subdev*")):
        return "SteamOS camera devices are missing. Restart Frame and check its own passthrough."


def load_debug(app):
    return runpy.run_path(str(app / "optical/frame_debug.py"))
