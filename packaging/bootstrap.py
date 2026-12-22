"""Download and install Controller Utils for Steam Frame."""

import argparse
import fcntl
import hashlib
import json
import os
import platform
import re
import runpy
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path, PurePosixPath
from urllib.parse import urlsplit

REPO = "kallupx/controller-utils"
RELEASES = f"https://github.com/{REPO}/releases"
API = f"https://api.github.com/repos/{REPO}/releases?per_page=30"
API_PAGE_LIMIT = 10
LIMIT = 128 * 1024 * 1024
DEBUG = None
VERSION = r"[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}"
TESTED_CHANNELS = ("stable", "beta")
PUBLIC_KEY = """-----BEGIN PUBLIC KEY-----
MCowBQYDK2VwAyEAgOeA07dV3lAIKraJnLObYbJJTd7F/n6YTLvCmnq4Xfo=
-----END PUBLIC KEY-----
"""


class ReleaseUnavailable(ValueError):
    pass


def download(url, path, maximum, *, headers=None):
    result = subprocess.run(
        [
            "/usr/bin/curl",
            "--fail",
            "--silent",
            "--show-error",
            "--location",
            "--proto",
            "=https",
            "--proto-redir",
            "=https",
            "--connect-timeout",
            "8",
            "--max-time",
            "90",
            "--max-filesize",
            str(maximum),
            "--output",
            path,
            "--write-out",
            "%{http_code}",
            *(("--dump-header", headers) if headers is not None else ()),
            url,
        ],
        capture_output=True,
        text=True,
        stdin=subprocess.DEVNULL,
        timeout=95,
    )
    if result.returncode == 22 and result.stdout == "404":
        raise ReleaseUnavailable(f"Release asset not found: {url}")
    if result.returncode and result.stderr:
        print(result.stderr.rstrip(), file=sys.stderr)
    result.check_returncode()
    if path.stat().st_size > maximum:
        raise ValueError("Update download is too large")


def paths(channel):
    metadata = f"frame-update-{channel}"
    return metadata + ".json", metadata + ".sig"


def artifact(channel, version):
    return f"controller-utils-frame-{channel}-{version}-linuxarm64.tar.gz"


def manifest(directory, key, channel):
    metadata, signature = (directory / name for name in paths(channel))
    if not 0 < metadata.stat().st_size <= 65536 or signature.stat().st_size != 64:
        raise ValueError("Invalid update signature or metadata size")
    subprocess.run(
        [
            "/usr/bin/openssl",
            "pkeyutl",
            "-verify",
            "-pubin",
            "-inkey",
            key,
            "-rawin",
            "-in",
            metadata,
            "-sigfile",
            signature,
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        timeout=10,
    )
    value = json.loads(metadata.read_bytes())
    if value.get("channel") != channel:
        raise ReleaseUnavailable("Invalid update metadata channel")
    if (
        value.get("schema") != 1
        or value.get("platform") != "linuxarm64"
        or not re.fullmatch(VERSION, value["version"])
        or type(value["sequence"]) is not int
        or not 0 < value["sequence"] < 2**63
        or type(value["size"]) is not int
        or not 0 < value["size"] <= LIMIT
        or value["artifact"] != artifact(channel, value["version"])
        or not re.fullmatch(r"[0-9a-f]{64}", value["sha256"])
    ):
        raise ValueError("Invalid update metadata")
    return value


def verify_archive(path, value):
    with path.open("rb") as source:
        if os.fstat(source.fileno()).st_size != value["size"]:
            raise ValueError("Update package size mismatch")
        if hashlib.file_digest(source, "sha256").hexdigest() != value["sha256"]:
            raise ValueError("Update package checksum mismatch")


def newer(value, current):
    version = tuple(map(int, value["version"].split(".")))
    installed = tuple(map(int, current["version"].split(".")))
    return value["sequence"] > current["sequence"] and version > installed


def extract(path, directory):
    entries = set()
    size = 0
    with tarfile.open(path, "r:gz") as archive:
        for member in archive:
            parts = PurePosixPath(member.name)
            if (
                parts.is_absolute()
                or ".." in parts.parts
                or not parts.parts
                or parts in entries
                or len(entries) >= 1024
                or not (member.isfile() or member.isdir())
            ):
                raise ValueError("Invalid update package contents")
            entries.add(parts)
            size += member.size
            if size > 256 * 1024 * 1024:
                raise ValueError("Update package expands beyond its size limit")
            archive.extract(member, directory, filter="data")


def choose_release(directory, key, channel):
    try:
        return fetch_manifest(directory, key, channel)
    except ReleaseUnavailable:
        pass
    index, headers = directory / "releases.json", directory / "release-headers"
    names = set(paths(channel))
    url = API
    for _ in range(API_PAGE_LIMIT):
        download(url, index, 2 * 1024 * 1024, headers=headers)
        tags = [
            release["tag_name"]
            for release in json.loads(index.read_bytes())
            if not release["draft"]
            and re.fullmatch("v" + VERSION, release["tag_name"])
            and names <= {asset["name"] for asset in release["assets"]}
        ]
        if tags:
            tag = max(tags, key=lambda tag: tuple(map(int, tag[1:].split("."))))
            return fetch_manifest(directory, key, channel, tag)
        final_headers = headers.read_text().strip().split("\n\n")[-1]
        links = re.findall(r"^link:[ \t]*(.*)$", final_headers, re.I | re.M)
        next_page = re.search(r'<([^<>]+)>;\s*rel="next"', ",".join(links))
        if not next_page:
            break
        url = next_page[1]
        parsed = urlsplit(url)
        if parsed.scheme != "https" or parsed.netloc != "api.github.com":
            raise ValueError("Invalid next release page")
    return None


def save_status(data, channel, state, message):
    if DEBUG:
        DEBUG["record"](f"Updater channel={channel} state={state}: {message}", data)
    with tempfile.NamedTemporaryFile(mode="w", dir=data, delete=False) as out:
        path = Path(out.name)
        try:
            json.dump(dict(channel=channel, state=state, message=message), out)
            out.flush()
            os.replace(path, data / "frame-update.json")
        finally:
            path.unlink(missing_ok=True)


def fetch_manifest(work, key, channel, tag=None):
    base = f"{RELEASES}/download/{tag}" if tag else f"{RELEASES}/latest/download"
    for name, maximum in zip(paths(channel), (65536, 64)):
        download(f"{base}/{name}", work / name, maximum)
    value = manifest(work, key, channel)
    if tag is not None and tag != "v" + value["version"]:
        raise ValueError("Update metadata does not match its release")
    return value


def fetch_bundle(work, value):
    bundle = work / value["artifact"]
    download(f"{RELEASES}/download/v{value['version']}/{bundle.name}", bundle, value["size"])
    verify_archive(bundle, value)
    return bundle


def check(root, data, channel, current):
    pending = data / f"frame-update-{channel}"
    key = root / "assets/update-public.pem"
    save_status(data, channel, "busy", "Checking for updates…")
    with tempfile.TemporaryDirectory(prefix="frame-download-", dir=data) as temp:
        work = Path(temp)
        value = choose_release(work, key, channel)
        if value is None:
            save_status(data, channel, "idle", "No updates have been published for this channel.")
            return
        if not newer(value, current):
            save_status(data, channel, "idle", "You’re up to date.")
            return
        bundle = fetch_bundle(work, value)
        pending.mkdir(mode=0o700, exist_ok=True)
        for name in (bundle.name, *paths(channel)):
            os.replace(work / name, pending / name)
    save_status(data, channel, "ready", f"Version {value['version']} is ready to install.")


def unpack_package(directory, value, path):
    verify_archive(path, value)
    extract(path, directory)
    package = directory / path.name.removesuffix("-linuxarm64.tar.gz")
    if json.loads((package / "app/release.json").read_bytes()) != {
        field: value[field] for field in ("version", "sequence", "platform")
    }:
        raise ValueError("Update package does not match the signed release")
    return package


def install_bundle(data, channel, value, path, mode):
    save_status(data, channel, "busy", "Installing update…")
    with tempfile.TemporaryDirectory(prefix="frame-update-", dir=data) as temp:
        package = unpack_package(Path(temp), value, path)
        subprocess.run(
            [sys.executable, "-B", package / "install.py", mode],
            check=True,
            stdin=subprocess.DEVNULL,
        )
    path.unlink()
    save_status(data, channel, "idle", f"Installed version {value['version']}.")


def apply(root, data, channel, current):
    pending = data / f"frame-update-{channel}"
    if not (pending / paths(channel)[0]).is_file():
        check(root, data, channel, current)
        return
    value = manifest(pending, root / "assets/update-public.pem", channel)
    if not newer(value, current):
        save_status(data, channel, "idle", "You’re up to date.")
        return
    install_bundle(data, channel, value, pending / value["artifact"], "--unattended")


def frame_setting(name):
    return subprocess.check_output(
        ["/usr/bin/atomupd-manager", name], text=True, timeout=10
    ).strip()


def frame_channel():
    channel = frame_setting("tracked-branch")
    if not re.fullmatch(r"[a-z][a-z0-9._-]{0,63}", channel):
        raise ValueError("Could not identify the SteamOS channel")
    return channel


def setup_terminal():
    terminal_path = next(
        (
            os.ttyname(stream.fileno())
            for stream in (sys.stdin, sys.stdout, sys.stderr)
            if stream.isatty()
        ),
        None,
    )
    if terminal_path is None:
        raise ValueError("Open a terminal on Frame or connect using ssh -t before running setup")
    return terminal_path


def terminal_setup(data, package, uninstall, *, expect_branch=None):
    install_args = ["--uninstall"] if uninstall else []
    with open(setup_terminal(), "r+b", buffering=0) as terminal:
        if expect_branch is None:
            terminal.write(b"Steam and SteamVR will restart. Continue? [y/N] ")
            if terminal.readline().strip().lower() not in (b"y", b"yes"):
                return 0
        else:
            # The signed installer confirms the OS branch and prompts in tmux.
            install_args = ["--expect-branch", expect_branch]
        data.mkdir(parents=True, exist_ok=True, mode=0o700)
        job = Path(tempfile.mkdtemp(prefix="setup-", dir=data))
        staged = job / "package"
        log = job / "output.log"
        tmux = ["/usr/bin/tmux", "-S", job / "socket"]
        env = {name: value for name, value in os.environ.items() if name != "TMUX"}
        try:
            shutil.move(package, staged)
            print(f"Setup log: {log}", flush=True)
            subprocess.run(
                [
                    "/usr/bin/systemd-run",
                    "--user",
                    "--scope",
                    "--quiet",
                    "--collect",
                    "--expand-environment=no",
                    f"--unit=controller-utils-{job.name}",
                    *tmux,
                    "-f",
                    "/dev/null",
                    "new-session",
                    "-d",
                    "-s",
                    "setup",
                    "/bin/bash",
                    "-c",
                    'job=$1; shift; "$@" 2>&1 | tee "$job/output.log"\n'
                    "result=${PIPESTATUS[0]}\n"
                    'rm -rf -- "$job/package"\n'
                    'printf "%s\\n" "$result" > "$job/status.next"\n'
                    'mv -- "$job/status.next" "$job/status"',
                    "controller-utils-setup",
                    job,
                    sys.executable,
                    "-B",
                    staged / "install.py",
                    *install_args,
                ],
                env=env,
                check=True,
            )
        except (
            OSError,
            subprocess.SubprocessError,
        ):
            shutil.rmtree(job)
            raise
        subprocess.run(
            [*tmux, "attach-session", "-t", "setup"],
            env=env,
            stdin=terminal,
            stdout=terminal,
            stderr=terminal,
            check=False,
        )
    active = subprocess.run(
        [*tmux, "has-session", "-t", "setup"], capture_output=True, env=env, check=False
    )
    if (job / "status").is_file():
        result = int((job / "status").read_text())
        if result == 0:
            shutil.rmtree(job)
        else:
            print(f"Setup failed. See {log}.", file=sys.stderr)
        return result
    if active.returncode != 0:
        raise RuntimeError(f"Setup stopped. See {log}.")
    print(f"Setup is still running. See {log}.")
    return 0


def bootstrap(arguments):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--channel", choices=TESTED_CHANNELS)
    parser.add_argument("--uninstall", action="store_true", help="Remove Controller Utils")
    args = parser.parse_args(arguments)
    if (
        os.geteuid() == 0
        or platform.machine() != "aarch64"
        or frame_setting("tracked-variant") != "vr"
    ):
        raise ValueError("Run setup as the Steam Frame user")
    os.environ["XDG_RUNTIME_DIR"] = f"/run/user/{os.getuid()}"
    os.environ.pop("DBUS_SESSION_BUS_ADDRESS", None)
    branch = frame_channel()
    untested = branch not in TESTED_CHANNELS
    channel = "beta" if untested else branch
    if args.channel is not None and args.channel != channel:
        raise ValueError(f"SteamOS {branch} requires the {channel} package")
    expect_branch = branch if untested and not args.uninstall else None
    if expect_branch is not None:
        setup_terminal()
    base = Path.home() / ".local/share/controller-utils"
    tag = None
    if args.uninstall:
        release = base / "app/release.json"
        if not release.is_file():
            raise ValueError("Controller Utils is not installed")
        current = json.loads(release.read_bytes())
        version = current["version"]
        if not re.fullmatch(VERSION, version):
            raise ValueError("Invalid installed release version")
        if tuple(map(int, version.split("."))) < (0, 3, 0):
            return subprocess.run(["/bin/sh", base / "app/uninstall.sh"], check=False).returncode
        tag = f"v{version}"
    with tempfile.TemporaryDirectory(prefix="controller-utils-") as temp:
        work = Path(temp)
        key = work / "public.pem"
        key.write_text(PUBLIC_KEY)
        value = (
            fetch_manifest(work, key, channel, tag) if tag else choose_release(work, key, channel)
        )
        if value is None:
            raise ValueError(f"No Controller Utils release is available for SteamOS {channel}")
        target = f"SteamOS {branch}"
        if untested:
            target += " (SteamOS Beta package)"
        print(f"Downloading Controller Utils v{value['version']} for {target}...", flush=True)
        if args.uninstall and any(value[field] != current[field] for field in current):
            raise ValueError("Use the package matching the installed Controller Utils build")
        package = unpack_package(work, value, fetch_bundle(work, value))
        if expect_branch is not None:
            record = json.loads((package / "frame-package.json").read_bytes())
            if (
                record.get("channel") != channel
                or record.get("untested_channel_prompt") is not True
            ):
                raise ValueError(
                    f"SteamOS {branch.capitalize()} is untested and unsupported. "
                    "Installing here requires a newer signed SteamOS Beta package."
                )
            return terminal_setup(base / "app-data", package, False, expect_branch=expect_branch)
        return terminal_setup(base / "app-data", package, args.uninstall)


def main(arguments=None):
    global DEBUG
    arguments = sys.argv[1:] if arguments is None else arguments
    base = Path.home() / ".local/share/controller-utils"
    if os.geteuid() != 0 and (base / "app-data/debug-capture.json").is_file():
        try:
            DEBUG = runpy.run_path(str(base / "app/optical/frame_debug.py"))
        except OSError:
            pass  # The standalone installer also supports older installations.
    if not arguments or arguments[0] not in ("check", "apply"):
        try:
            if DEBUG:
                DEBUG["record"]("Terminal setup started")
            result = bootstrap(arguments)
            if DEBUG:
                DEBUG["record"](f"Terminal setup exit={result}")
            return result
        except (
            OSError,
            ValueError,
            RuntimeError,
            KeyError,
            TypeError,
            tarfile.TarError,
            subprocess.SubprocessError,
        ) as error:
            if DEBUG:
                DEBUG["failure"]("Terminal setup", error)
            print(f"Controller Utils: {error}", file=sys.stderr)
            return 1
    mode = arguments[0]
    root = Path(__file__).resolve().parent
    data = root.parent / "app-data"
    channel = ""
    try:
        channel = frame_channel()
        current = json.loads((root / "release.json").read_bytes())
        operation = check if mode == "check" else apply
        with (data / "frame-update.lock").open("a") as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as error:
                if DEBUG:
                    DEBUG["failure"]("Updater " + mode + " lock", error, data)
                print("A Controller Utils update is already running.", file=sys.stderr)
                return 1
            if channel not in TESTED_CHANNELS:
                save_status(
                    data,
                    channel,
                    "idle",
                    f"SteamOS {channel.capitalize()} requires the terminal installer for updates.",
                )
                return 0
            operation(root, data, channel, current)
    except (
        OSError,
        ValueError,
        KeyError,
        TypeError,
        tarfile.TarError,
        subprocess.SubprocessError,
    ) as error:
        if DEBUG:
            DEBUG["failure"]("Updater " + mode, error, data)
        print(f"Controller Utils update: {error}", file=sys.stderr)
        message = "Couldn’t install the update. Check for updates to retry."
        if mode == "check":
            message = "Couldn’t check for updates. Try again later."
        save_status(data, channel, "error", message)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
