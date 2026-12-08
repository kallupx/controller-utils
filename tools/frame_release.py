"""Shared Frame release formats and signing commands."""

import re
import subprocess

CHANNELS = ("stable", "beta")
VERSION_RE = re.compile(r"[0-9]{1,6}(\.[0-9]{1,6}){2}")
BUILD_ID_RE = re.compile(r"[0-9]{8}\.[0-9]+")


def artifact(channel, version):
    return f"controller-utils-frame-{channel}-{version}-linuxarm64.tar.gz"


def paths(channel):
    return f"frame-update-{channel}.json", f"frame-update-{channel}.sig"


def ed25519(key, message, signature, *, verify=False):
    mode = ["-verify", "-pubin"] if verify else ["-sign"]
    output = "-sigfile" if verify else "-out"
    subprocess.run(
        ["openssl", "pkeyutl", *mode, "-inkey", key, "-rawin", "-in", message, output, signature],
        check=True,
        timeout=10,
    )


def is_arm64(data):
    return data[:6] == b"\x7fELF\x02\x01" and data[18:20] == b"\xb7\x00"
