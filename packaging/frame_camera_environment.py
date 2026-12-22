#!/usr/bin/env python3
"""Preserve SteamVR's registered camera preloads before starting its processes."""

import json
import re
import subprocess
import sys
from pathlib import Path

app = Path(__file__).resolve().parent
if __name__ == "__main__":
    sys.path.insert(0, str(app))

from frame_common import HOOK_NAMES, atomic_write  # noqa: E402

PATH_ERRORS = (OSError, RuntimeError)


def registered_preloads():
    # Environment excludes EnvironmentFiles, in particular our previous generated list.
    output = subprocess.check_output(
        [
            "/usr/bin/busctl",
            "--user",
            "--json=short",
            "get-property",
            "org.freedesktop.systemd1",
            "/org/freedesktop/systemd1/unit/steamvr_2eservice",
            "org.freedesktop.systemd1.Service",
            "Environment",
        ],
        text=True,
        timeout=5,
    )
    reply = json.loads(output)
    if (
        not isinstance(reply, dict)
        or reply.get("type") != "as"
        or not isinstance(settings := reply.get("data"), list)
        or not all(isinstance(s, str) for s in settings)
    ):
        raise ValueError("Invalid SteamVR service environment")
    return next(
        (s.removeprefix("LD_PRELOAD=") for s in reversed(settings) if s.startswith("LD_PRELOAD=")),
        "",
    )


def preload_list(registered, optical):
    ours = [optical / name for name in HOOK_NAMES]
    seen = {path.resolve() for path in ours}
    external = []
    for name in re.split(r"[: \t]+", registered):
        # Import only explicit, literal absolute paths, never names resolved by the loader.
        if not re.fullmatch(r"/[a-zA-Z0-9_.+/@%=-]+", name):
            continue
        path = Path(name)
        try:
            resolved = path.resolve(strict=True)
            if resolved in seen or not resolved.is_file():
                continue
        except PATH_ERRORS:
            continue
        external.append(path)
        seen.add(resolved)
    return [*external, *ours] if external else []


def refresh(optical, output):
    output.unlink(missing_ok=True)
    paths = preload_list(registered_preloads(), optical)
    if paths:
        atomic_write(output, "LD_PRELOAD=" + ":".join(map(str, paths)) + "\n")


if __name__ == "__main__":
    try:
        refresh(app / "optical", app.parent / "app-data/camera-hook-merged.env")
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Controller Utils could not preserve the SteamVR service preloads: {error}")
