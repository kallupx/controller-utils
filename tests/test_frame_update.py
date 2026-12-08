import contextlib
import fcntl
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packaging"))
import bootstrap as updater


class FrameUpdateTest(unittest.TestCase):
    release = {"version": "0.3.0", "sequence": 15, "platform": "linuxarm64"}
    current = {"version": "0.2.0", "sequence": 14, "platform": "linuxarm64"}

    @classmethod
    def setUpClass(cls):
        keys = Path(cls.enterClassContext(tempfile.TemporaryDirectory()))
        cls.key, cls.public = keys / "key.pem", keys / "public.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", cls.key], check=True)
        subprocess.run(
            ["openssl", "pkey", "-in", cls.key, "-pubout", "-out", cls.public], check=True
        )

    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.root = self.work / "app"
        self.data = self.work / "app-data"
        self.feed = self.work / "feed"
        self.base = self.work / ".local/share/controller-utils"
        self.data.mkdir()
        self.feed.mkdir()
        assets = self.root / "assets"
        assets.mkdir(parents=True)
        self.public_key = assets / "update-public.pem"
        shutil.copyfile(self.public, self.public_key)
        self.marker = self.data / "installed"
        self.status = self.data / "frame-update.json"
        (self.data / "calibration").write_text("preserve this")
        (self.root / "release.json").write_text(json.dumps(self.release))
        self.branch = "stable"
        self.downloads = []
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def sign(self, channel, mode="--unattended", *, untested_prompt=False):
        filename = updater.artifact(channel, self.release["version"])
        package = self.work / filename.removesuffix("-linuxarm64.tar.gz")
        (package / "app").mkdir(parents=True)
        (package / "app/release.json").write_text(json.dumps(self.release))
        (package / "frame-package.json").write_text(
            json.dumps(dict(channel=channel, untested_channel_prompt=untested_prompt))
        )
        (package / "install.py").write_text(
            "import sys\nfrom pathlib import Path\n"
            f"assert sys.argv[1:] == {[mode] if mode else []!r}\n"
            f"Path({str(self.marker)!r}).touch()\n"
        )
        archive = self.feed / filename
        with tarfile.open(archive, "w:gz") as contents:
            contents.add(package, arcname=package.name)
        metadata, signature = (self.feed / name for name in updater.paths(channel))
        metadata.write_text(
            json.dumps(
                dict(
                    schema=1,
                    channel=channel,
                    **self.release,
                    artifact=filename,
                    size=archive.stat().st_size,
                    sha256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                )
            )
        )
        subprocess.run(
            [
                "openssl",
                "pkeyutl",
                "-sign",
                "-inkey",
                self.key,
                "-rawin",
                "-in",
                metadata,
                "-out",
                signature,
            ],
            check=True,
        )
        return archive

    def download(self, url, path, maximum, *, headers=None):
        self.downloads.append(url)
        self.assertIsNone(headers)
        base = updater.RELEASES
        self.assertTrue(
            url.startswith((f"{base}/latest/download/", f"{base}/download/v0.3.0/")), url
        )
        content = (self.feed / path.name).read_bytes()
        self.assertLessEqual(len(content), maximum)
        path.write_bytes(content)

    def mock_bootstrap(self, setup, terminal=None):
        self.enterContext(patch.object(Path, "home", return_value=self.work))
        self.enterContext(patch("os.geteuid", return_value=1000))
        self.enterContext(patch("platform.machine", return_value="aarch64"))
        self.enterContext(
            patch.dict(
                os.environ,
                XDG_RUNTIME_DIR="/run/user/1000/nested_plasma",
                DBUS_SESSION_BUS_ADDRESS="unix:path=/tmp/desktop-bus",
            )
        )
        self.enterContext(
            patch.multiple(
                updater,
                PUBLIC_KEY=self.public.read_text(),
                download=self.download,
                frame_setting=lambda name: self.branch if name == "tracked-branch" else "vr",
                terminal_setup=setup,
                setup_terminal=terminal
                if terminal is not None
                else Mock(return_value="/dev/pts/1"),
            )
        )

    def test_busy_updater_preserves_the_running_operations_status(self):
        before = b'{"state":"busy","message":"Installing update"}'
        self.status.write_bytes(before)
        with (
            (self.data / "frame-update.lock").open("a") as lock,
            patch.multiple(
                updater, __file__=str(self.root / "frame_update.py"), frame_channel=lambda: "beta"
            ),
            contextlib.redirect_stderr(io.StringIO()) as stderr,
        ):
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertEqual(updater.main(["check"]), 1)
        self.assertIn("already running", stderr.getvalue())
        self.assertEqual(self.status.read_bytes(), before)

    def test_signed_update_stages_and_applies_using_latest_without_api_calls(self):
        archive = self.sign("beta")
        self.sign("stable")
        with patch.object(updater, "download", self.download):
            updater.check(self.root, self.data, "beta", self.current)
        self.assertEqual(
            self.downloads,
            [
                *(f"{updater.RELEASES}/latest/download/{name}" for name in updater.paths("beta")),
                f"{updater.RELEASES}/download/v0.3.0/{archive.name}",
            ],
        )
        self.assertFalse(self.marker.exists())
        self.assertEqual(json.loads(self.status.read_bytes())["state"], "ready")
        updater.apply(self.root, self.data, "beta", self.current)
        self.assertTrue(self.marker.exists())
        self.assertEqual((self.data / "calibration").read_text(), "preserve this")

    def test_release_fallback_follows_next_page_to_a_matching_channel(self):
        self.sign("beta")
        page2 = "https://api.github.com/repositories/123/releases?per_page=30&page=2"
        seen = []

        def release(tag, channel, draft=False):
            return {
                "tag_name": tag,
                "draft": draft,
                "assets": [{"name": name} for name in updater.paths(channel)],
            }

        def download(url, path, maximum, *, headers=None):
            seen.append(url)
            if "/latest/download/" in url:
                raise updater.ReleaseUnavailable(url)
            if url == updater.API:
                path.write_text(
                    json.dumps([release(f"v0.{minor}.0", "stable") for minor in range(4, 34)])
                )
                headers.write_text(
                    f'HTTP/2 200\nLink: <{page2}>; rel="next", <{page2}>; rel="last"\n\n'
                )
            elif url == page2:
                path.write_text(
                    json.dumps(
                        [
                            release("v0.9.0", "beta", draft=True),
                            release("v0.3.0-preview", "beta"),
                            release("v0.2.0", "beta"),
                            release("v0.3.0", "beta"),
                        ]
                    )
                )
                headers.write_text("HTTP/2 200\n\n")
            else:
                self.download(url, path, maximum)

        with patch.object(updater, "download", download):
            value = updater.choose_release(self.work, self.public_key, "beta")
        self.assertEqual(value["version"], "0.3.0")
        self.assertEqual(
            seen,
            [
                f"{updater.RELEASES}/latest/download/frame-update-beta.json",
                updater.API,
                page2,
                *(f"{updater.RELEASES}/download/v0.3.0/{name}" for name in updater.paths("beta")),
            ],
        )

    def test_download_distinguishes_missing_latest_assets_from_api_errors(self):
        args = ("https://example.test/asset", self.work / "asset", 64)
        with patch.object(subprocess, "run") as run:
            run.return_value = subprocess.CompletedProcess([], 22, stdout="404")
            with self.assertRaises(updater.ReleaseUnavailable):
                updater.download(*args)
            run.return_value = subprocess.CompletedProcess([], 22, stdout="403")
            with self.assertRaises(subprocess.CalledProcessError):
                updater.download(*args)

    def test_bootstrap_uses_signed_packages_for_install_and_removal(self):
        self.assertEqual(updater.PUBLIC_KEY, (ROOT / "assets/update-public.pem").read_text())
        self.sign("stable", mode=None)
        self.sign("beta", mode="--uninstall")
        (self.base / "app").mkdir(parents=True)
        (self.base / "app/release.json").write_text(json.dumps(self.release))

        def setup(data, package, uninstall):
            self.assertEqual(data, self.base / "app-data")
            self.assertEqual(os.environ["XDG_RUNTIME_DIR"], f"/run/user/{os.getuid()}")
            self.assertNotIn("DBUS_SESSION_BUS_ADDRESS", os.environ)
            command = [sys.executable, package / "install.py"]
            if uninstall:
                command.append("--uninstall")
            return subprocess.run(command, check=True).returncode

        self.mock_bootstrap(setup)
        for self.branch, args in (
            ("stable", ["--channel", "stable"]),
            ("beta", ["--uninstall"]),
            ("main", ["--uninstall"]),
        ):
            with self.subTest(branch=self.branch):
                self.assertEqual(updater.bootstrap(args), 0)
                self.assertTrue(self.marker.is_file())
                self.marker.unlink()
        with self.assertRaisesRegex(ValueError, "requires the beta package"):
            updater.bootstrap(["--channel", "stable"])

    def test_bootstrap_keeps_uninstall_script_support_for_old_releases(self):
        (self.base / "app").mkdir(parents=True)
        (self.base / "app/release.json").write_text(json.dumps(self.current))
        (self.base / "app/uninstall.sh").write_text("exit 7\n")
        setup = Mock()
        self.mock_bootstrap(setup)
        self.assertEqual(updater.bootstrap(["--uninstall"]), 7)
        self.assertFalse(self.downloads)
        setup.assert_not_called()

    def test_untested_bootstrap_routes_only_a_signed_beta_package_to_the_prompt(self):
        setup, terminal = Mock(return_value=0), Mock(return_value="/dev/pts/1")
        self.mock_bootstrap(setup, terminal)
        archive = self.sign("beta", untested_prompt=True)
        for self.branch in ("main", "preview", "canary-next"):
            with self.subTest(branch=self.branch):
                setup.reset_mock()
                self.assertEqual(updater.bootstrap([]), 0)
                setup.assert_called_once()
                self.assertEqual(setup.call_args.kwargs, {"expect_branch": self.branch})
                self.assertIn("-beta-", setup.call_args.args[1].name)
        setup.reset_mock()
        signature = self.feed / updater.paths("beta")[1]
        saved = signature.read_bytes()
        signature.write_bytes(bytes(64))
        with self.assertRaises(subprocess.CalledProcessError):
            updater.bootstrap([])
        signature.write_bytes(saved)
        original = archive.read_bytes()
        archive.write_bytes(bytes(len(original)))
        with self.assertRaisesRegex(ValueError, "checksum"):
            updater.bootstrap([])
        terminal.side_effect = ValueError("requires a terminal")
        self.downloads.clear()
        with self.assertRaisesRegex(ValueError, "requires a terminal"):
            updater.bootstrap([])
        self.assertFalse(self.downloads)
        setup.assert_not_called()

    def test_old_signed_beta_package_is_unavailable_for_untested_install(self):
        self.branch = "main"
        self.sign("beta")
        setup = Mock()
        self.mock_bootstrap(setup)
        with self.assertRaisesRegex(ValueError, "newer signed SteamOS Beta package"):
            updater.bootstrap([])
        setup.assert_not_called()

    def test_untested_updater_skips_the_feed_and_names_the_actual_branch(self):
        with patch.multiple(
            updater,
            __file__=str(self.root / "frame_update.py"),
            check=Mock(),
            apply=Mock(),
            frame_setting=lambda _: self.branch,
        ):
            for self.branch in ("main", "preview", "testing"):
                for mode in ("check", "apply"):
                    with self.subTest(branch=self.branch, mode=mode):
                        self.assertEqual(updater.main([mode]), 0)
                        status = json.loads(self.status.read_bytes())
                        self.assertEqual(status["channel"], self.branch)
                        self.assertIn("terminal installer", status["message"])
            updater.check.assert_not_called()
            updater.apply.assert_not_called()

    def test_signature_and_archive_are_checked_before_install(self):
        archive = self.sign("stable")
        metadata = self.feed / updater.paths("stable")[0]
        value = updater.manifest(self.feed, self.public_key, "stable")
        metadata.write_bytes(metadata.read_bytes() + b" ")
        with self.assertRaises(subprocess.CalledProcessError):
            updater.manifest(self.feed, self.public_key, "stable")
        archive.write_bytes(b"x" * value["size"])
        with self.assertRaisesRegex(ValueError, "checksum"):
            updater.verify_archive(archive, value)
        self.assertFalse(self.marker.exists())

    def test_archive_cannot_write_outside_its_directory(self):
        archive = self.work / "invalid.tar.gz"
        with tarfile.open(archive, "w:gz") as contents:
            contents.add(self.key, arcname="../escape")
        with self.assertRaisesRegex(ValueError, "contents"):
            updater.extract(archive, self.feed)
        self.assertFalse((self.work / "escape").exists())
