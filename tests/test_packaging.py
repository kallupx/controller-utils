import ast
import hashlib
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / name) for name in ("tools", "packaging")]
import frame_install
import frame_release
import sign_frame_release
import stage_frame
from frame_camera_calibration import factory
from frame_camera_runtime import NUMPY, numpy_python


def frame_source(path):
    if path.suffix == ".py":
        if path.parent == ROOT / "build/optical":
            path = ROOT / "tools" / path.name
        return path.read_bytes()
    return b"\x7fELF\x02\x01" + bytes(12) + b"\xb7\x00" + path.name.encode()


class FramePackageTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def test_channels_contain_verified_independent_packages(self):
        stable, beta = self.root / "stable", self.root / "beta"
        with (
            patch.object(stage_frame, "read_source", side_effect=frame_source),
            patch.object(stage_frame, "check_stable_abi") as check_abi,
        ):
            stage_frame.stage(stable, "stable")
            stable_checks = check_abi.call_count
            stage_frame.stage(beta, "beta")
        self.assertGreater(stable_checks, 0)
        self.assertEqual(check_abi.call_count, stable_checks)
        for channel, package in (("stable", stable), ("beta", beta)):
            self.assertEqual(
                frame_install.verify_package(package),
                (channel, stage_frame.STEAMOS_BUILDS[channel]),
            )
            manifest = json.loads((package / "frame-package.json").read_bytes())
            if channel == "beta":
                self.assertIs(manifest["untested_channel_prompt"], True)
            else:
                self.assertNotIn("untested_channel_prompt", manifest)
            self.assertLessEqual(
                {
                    "frame_common.py",
                    "app/frame_common.py",
                    "app/optical/frame_camera_hook.so",
                    "app/frame_camera_environment.py",
                    "app/native-driver/bin/linuxarm64/driver_controllerutils_native.so",
                },
                manifest["files"].keys(),
            )
            self.assertFalse(
                any(
                    "native-tracker" in name or "controller-utils-helper" in name
                    for name in manifest["files"]
                )
            )
        common = (ROOT / "packaging/frame_common.py").read_bytes()
        self.assertEqual((beta / "frame_common.py").read_bytes(), common)
        self.assertEqual((beta / "app/frame_common.py").read_bytes(), common)
        self.check_staged_imports(beta)
        (beta / "app/controller-utils").write_bytes(b"changed")
        self.assertEqual(frame_install.verify_package(stable)[0], "stable")
        with self.assertRaisesRegex(ValueError, "checksum"):
            frame_install.verify_package(beta)

    def check_staged_imports(self, package):
        python = [sys.executable, "-IB"]
        subprocess.run(
            [sys.executable, "-I", package / "install.py", "--help"],
            cwd=self.root,
            capture_output=True,
            check=True,
            timeout=5,
        )
        frame_install.verify_package(package)
        debug = subprocess.run(
            [*python, package / "app/optical/frame_debug.py", "save", self.root],
            cwd=self.root,
            capture_output=True,
            text=True,
            timeout=5,
        )
        self.assertEqual(debug.returncode, 1)
        self.assertIn("Enable Debug logging", json.loads(debug.stdout)["message"])
        helper = package / "app/frame_camera_environment.py"
        alias = self.root / "frame_camera_environment.py"
        alias.symlink_to(helper)
        external = self.root / "external.so"
        external.touch()
        settings = json.dumps({"type": "as", "data": [f"LD_PRELOAD={external}"]})
        subprocess.run(
            [
                *python,
                "-c",
                "import runpy, subprocess, sys; "
                f"subprocess.check_output = lambda *a, **k: {settings!r}; "
                "runpy.run_path(sys.argv[1], run_name='__main__')",
                alias,
            ],
            cwd=self.root,
            capture_output=True,
            check=True,
            timeout=5,
        )
        merged = package / "app-data/camera-hook-merged.env"
        self.assertTrue(merged.read_text().startswith(f"LD_PRELOAD={external}:"))
        merged.unlink()
        merged.parent.rmdir()

    def test_arm64_header_and_build_id_are_required(self):
        self.assertTrue(frame_release.is_arm64(frame_source(Path("binary"))))
        for data in (
            b"desktop",
            b"\x7fELF\x01\x01" + bytes(12) + b"\xb7\x00",
            b"\x7fELF\x02\x01" + bytes(12) + b"\x3e\x00",
        ):
            self.assertFalse(frame_release.is_arm64(data))
        with (
            patch.object(stage_frame, "read_source", return_value=b"desktop"),
            self.assertRaisesRegex(ValueError, "ARM64"),
        ):
            stage_frame.stage(self.root / "package", "stable")
        with self.assertRaisesRegex(ValueError, "Invalid SteamOS build ID"):
            stage_frame.stage(self.root / "package", "beta", "20261201")

    def test_stable_rejects_glibc_above_239(self):
        with patch.object(stage_frame.subprocess, "check_output") as output:
            output.return_value = "Name: GLIBC_2.39"
            stage_frame.check_stable_abi(Path("controller-utils"))
            output.return_value += " Name: GLIBC_2.43"
            with self.assertRaisesRegex(ValueError, "newer than SteamOS stable"):
                stage_frame.check_stable_abi(Path("controller-utils"))

    def test_archive_has_deterministic_tar_and_gzip_metadata(self):
        package = self.root / "package"
        package.mkdir()
        payload = package / "app"
        payload.write_text("test data")
        payload.chmod(0o755)
        manifest = package / "manifest"
        manifest.write_text("{}")
        manifest.chmod(0o644)
        first, second = self.root / "first.tar.gz", package / "second.tar.gz"
        stage_frame.write_archive(package, first)
        os.utime(package, (123456, 123456))
        os.utime(payload, (123456, 123456))
        package.chmod(0o700)
        manifest.chmod(0o600)
        stage_frame.write_archive(package, second)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        with tarfile.open(first) as archive:
            members = archive.getmembers()
            self.assertEqual(
                [(member.name, member.mode) for member in members],
                [("package", 0o755), ("package/app", 0o755), ("package/manifest", 0o644)],
            )
            for member in members:
                self.assertEqual((member.uid, member.gid, member.mtime), (0, 0, 0))
                self.assertEqual((member.uname, member.gname), ("", ""))

    def test_signing_uses_release_names_and_verifies_against_release_public_key(self):
        release = {"version": "1.2.3", "sequence": 99, "platform": "linuxarm64"}
        (self.root / "release.json").write_text(json.dumps(release))
        key = self.root / "private.pem"
        assets = self.root / "assets"
        assets.mkdir()
        public = assets / "update-public.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", key], check=True)
        subprocess.run(["openssl", "pkey", "-in", key, "-pubout", "-out", public], check=True)
        bundle = self.root / frame_release.artifact("stable", release["version"])
        bundle.write_bytes(b"test archive")
        with patch.object(sign_frame_release, "ROOT", self.root):
            sign_frame_release.sign(bundle, key, "stable")
            with self.assertRaisesRegex(ValueError, "does not match"):
                sign_frame_release.sign(bundle, key, "beta")
        metadata, signature = (self.root / name for name in frame_release.paths("stable"))
        self.assertEqual(signature.stat().st_size, 64)
        self.assertEqual(
            json.loads(metadata.read_bytes()),
            {
                **release,
                "schema": 1,
                "channel": "stable",
                "artifact": bundle.name,
                "size": 12,
                "sha256": hashlib.sha256(b"test archive").hexdigest(),
            },
        )
        metadata.write_text("{}")
        with self.assertRaises(subprocess.CalledProcessError):
            frame_release.ed25519(public, metadata, signature, verify=True)

    def test_bootstrap_runs_from_stdin_in_isolation(self):
        result = subprocess.run(
            [sys.executable, "-I", "-", "--help"],
            input=(ROOT / "packaging/bootstrap.py").read_text(),
            cwd=self.root,
            env={**os.environ, "HOME": str(self.root), "PYTHONPATH": ""},
            capture_output=True,
            text=True,
            check=True,
            timeout=5,
        )
        self.assertIn("--uninstall", result.stdout)

    def test_all_frame_scripts_support_python_312(self):
        scripts = [*(ROOT / "packaging").glob("*.py"), *(ROOT / "tools").glob("frame_*.py")]
        for script in scripts:
            with self.subTest(script=script.name):
                ast.parse(script.read_text(), filename=str(script), feature_version=(3, 12))


class FrameCameraPackageTest(unittest.TestCase):
    def test_camera_uses_the_installed_python_after_switching_channels(self):
        with tempfile.TemporaryDirectory() as directory:
            data = Path(directory)

            def provision(*args):
                if args[1:3] == ("-m", "venv"):
                    executable = args[-1] / "bin/python"
                    executable.parent.mkdir(parents=True)
                    executable.touch()

            with patch("frame_camera_runtime.run", side_effect=provision) as run:
                for tag in ("cpython-312", "cpython-314", "cpython-312"):
                    with patch.object(sys.implementation, "cache_tag", tag):
                        python = numpy_python(data)
                    self.assertEqual(python, data / f"numpy-{NUMPY}-{tag}/bin/python")
                    self.assertTrue(python.is_file())
                self.assertEqual(run.call_count, 6)

    def test_factory_calibration_uses_the_serial_and_pixel_convention(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "device_config.json").write_text('{"device_serial_number":"HEADSET"}')
            rig = {
                "metadata": {"device_serial": "HEADSET", "pixel_coordinates_convention": "integer"},
                "cameras": [
                    {
                        "sourceCamera": "slam_left",
                        "serial": "CAMERA",
                        "intrinsics": [{"cameraModel": "kb", "cx": 120, "cy": 100}],
                    }
                ],
            }
            (root / "xrservice.json").write_text(json.dumps(rig))
            value = factory(root)
            self.assertEqual(value["rig"]["metadata"]["pixel_coordinates_convention"], "float")
            self.assertEqual(value["rig"]["cameras"][0]["intrinsics"], {"cx": 120.5, "cy": 100.5})
            self.assertEqual(value["metadata"]["cameras"]["slam_left"]["serialNumber"], "CAMERA")


class PackagingEntryTest(unittest.TestCase):
    def test_invalid_native_arguments_do_not_open_runtime_or_controller_resources(self):
        for arguments in (["--unknown"], ["--show", "--background"]):
            result = subprocess.run(
                [str(ROOT / "build/controller-utils"), *arguments],
                capture_output=True,
                text=True,
                timeout=5,
            )
            self.assertEqual(result.returncode, 1)
            self.assertIn("usage:", result.stderr)
            self.assertFalse(result.stdout)

    def test_workflow_stages_and_uploads_only_the_selected_channel(self):
        workflow = (ROOT / ".github/workflows/release.yml").read_text()
        scripts = re.findall(r"^([ ]+)run: \|\n((?:\1[ ]+[^\n]*\n|\n)+)", workflow, re.M)
        (script,) = [textwrap.dedent(body) for _, body in scripts if "tools/stage_frame.py" in body]
        self.assertRegex(workflow, r"(?m)^\s*-?\s*uses: actions/upload-artifact@")
        self.assertIn(
            "name: controller-utils-frame-${{ inputs.channel }}-${{ github.sha }}", workflow
        )
        archive = re.search(r"^\s*path: (.+\.tar\.gz)$", workflow, re.M)[1]
        self.assertNotIn("gh release", workflow)
        stubs = """
make() {
    for argument; do
        case "$argument" in
            build/*) printf '#!/bin/sh\nexit 0\n' > "$argument"; chmod +x "$argument";;
        esac
    done
}
python3() {
    if [[ $1 == tools/stage_frame.py ]]; then printf '%s\n' "$@"; fi
}
"""
        for channel, build in (("stable", ""), ("beta", "20261201.123")):
            with self.subTest(channel=channel), tempfile.TemporaryDirectory() as directory:
                (Path(directory) / "build").mkdir()
                result = subprocess.run(
                    ["bash", "-eu", "-c", stubs + script],
                    cwd=directory,
                    env={**os.environ, "FRAME_CHANNEL": channel, "FRAME_BUILD": build},
                    check=True,
                    capture_output=True,
                    text=True,
                    timeout=10,
                )
                package = f"build/controller-utils-frame-{channel}"
                self.assertEqual(
                    result.stdout.splitlines(),
                    [
                        "tools/stage_frame.py",
                        "--channel",
                        channel,
                        "--output",
                        package,
                        "--archive",
                        f"{package}-linuxarm64.tar.gz",
                        *(("--build-id", build) if build else ()),
                    ],
                )
                self.assertEqual(
                    archive.replace("${{ inputs.channel }}", channel),
                    f"{package}-linuxarm64.tar.gz",
                )
