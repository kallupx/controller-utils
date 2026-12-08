import contextlib
import errno
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "packaging"))
import frame_camera_environment as camera
import frame_install as installer


class InstallerFixture(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.base = self.root / "installed"
        self.data = self.base / "app-data"
        self.app = self.base / "app"
        self.units = self.root / "systemd"
        self.desktop = self.root / "app.desktop"
        self.updater = self.root / "legacy-updater"
        self.rule = self.root / "70-controller-utils.rules"
        self.keep = self.root / "controller-utils-frame.conf"
        self.package = self.root / "package"
        (self.package / "app/native-driver").mkdir(parents=True)
        (self.package / "app/controller-utils").write_text("app")
        (self.package / "controller-utils").write_text("launcher")
        for path in (self.rule, self.keep):
            (self.package / path.name).write_text(path.name)
        self.enterContext(
            patch.multiple(
                installer,
                BASE=self.base,
                UNITS=self.units,
                DESKTOP=self.desktop,
                RULE=self.rule,
                KEEP=self.keep,
                LEGACY=(),
                LEGACY_UPDATER=self.updater,
                DEBUG=None,
            )
        )

    def mock(self, name, **kwargs):
        return self.enterContext(patch.object(installer, name, **kwargs))


class InstallerServicesTest(InstallerFixture):
    def test_service_start_retries_a_pending_stop(self):
        refused = subprocess.CompletedProcess(["systemctl"], 4, "", "Start refused")
        inactive = subprocess.CompletedProcess(["systemctl"], 0, "inactive", "")
        success = subprocess.CompletedProcess(["systemctl"], 0, "", "")
        systemctl = self.mock("systemctl", side_effect=[refused, inactive, success])
        self.enterContext(patch("time.sleep"))
        installer.start_service("steamvr.service")
        failed = subprocess.CompletedProcess(["systemctl"], 0, "failed", "")
        systemctl.side_effect = [refused, failed]
        with (
            contextlib.redirect_stderr(io.StringIO()) as notice,
            self.assertRaises(subprocess.CalledProcessError),
        ):
            installer.start_service("steamvr.service")
        self.assertIn("Start refused", notice.getvalue())

    def test_service_start_accepts_a_replacement_job(self):
        self.mock(
            "systemctl",
            side_effect=[
                subprocess.CompletedProcess([], 1),
                subprocess.CompletedProcess([], 0, "activating"),
                subprocess.CompletedProcess([], 0, "active"),
            ],
        )
        with patch("time.sleep"):
            installer.start_service("steamvr.service")

    def test_readiness_requires_camera_and_supported_gate_sockets(self):
        optical, input_gate, beam = drivers = [
            f"@controller-utils.{name}.v1.{os.getuid()}" for name in ("optical", "input", "beam")
        ]
        camera_socket = "/test/controller-utils-camera.sock"
        both = ("input", "beam")
        complete = [*drivers, camera_socket]
        for warning, sockets, gates, succeeds in (
            (None, drivers, both, False),
            (None, complete, both, True),
            ("Restart Frame", drivers, both, True),
            ("Restart Frame", drivers[:-1], both, False),
            (None, [optical, beam, camera_socket], ("beam",), True),
            (None, [optical, beam, camera_socket], both, False),
            (None, [optical, beam], ("beam",), False),
            (None, [optical, input_gate, camera_socket], ("beam",), False),
            (None, [optical, input_gate, camera_socket], ("input",), True),
            (None, [optical, camera_socket], ("input",), False),
            (None, [optical, camera_socket], (), True),
            (None, [optical], (), False),
            (None, [input_gate, beam, camera_socket], (), False),
        ):
            entries = "\n".join(f"0: 0 0 00010000 0 0 0 {name}" for name in sockets)
            entries += "\n0: 0 0 00000000 0 0 0 " + camera_socket
            with (
                self.subTest(warning=warning, sockets=sockets, gates=gates),
                patch.dict(os.environ, XDG_RUNTIME_DIR="/test"),
                patch("runpy.run_path", return_value={"camera_device_warning": lambda: warning}),
                patch.object(Path, "read_text", return_value=entries),
                patch("time.monotonic", side_effect=[0, 0, 91]),
                patch("time.sleep"),
                contextlib.redirect_stderr(io.StringIO()) as notice,
            ):
                if succeeds:
                    installer.ready(gates)
                else:
                    with self.assertRaisesRegex(RuntimeError, "connections"):
                        installer.ready(gates)
                self.assertEqual(notice.getvalue().strip(), warning or "")

    def test_concurrent_setup_explains_lock_and_allows_retry(self):
        with installer.setup_lock(self.root):
            with self.assertRaisesRegex(RuntimeError, "Another Controller Utils setup"):
                with installer.setup_lock(self.root):
                    self.fail("Two installers acquired the same lock")
        with installer.setup_lock(self.root):
            pass


class InstallerMainTest(InstallerFixture):
    tested = "20261201.6121205"

    def setUp(self):
        super().setUp()
        self.verify = self.mock("verify_package", return_value=("stable", self.tested))
        self.calibrate = self.mock("calibration", return_value="calibration")
        self.install = self.mock("install")
        self.uninstall = self.mock("uninstall")
        self.os_release = self.mock("os_release", return_value={"BUILD_ID": self.tested})
        self.compatibility = 0
        self.branch = "stable"
        self.mock("command", side_effect=self.command)
        self.enterContext(patch("os.geteuid", return_value=1000))
        self.enterContext(patch("platform.machine", return_value="aarch64"))
        self.branch_command = self.enterContext(
            patch("subprocess.check_output", side_effect=lambda *a, **kw: self.branch)
        )
        self.palm = self.enterContext(patch("subprocess.run"))

    def command(self, *args, **kwargs):
        if args[-1] == "tracked-variant":
            return subprocess.CompletedProcess(args, 0, "vr")
        return subprocess.CompletedProcess(args, self.compatibility)

    def run_setup(self, *args):
        with (
            patch.object(sys, "argv", ["install.py", *args]),
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            installer.main()
        return output.getvalue()

    def test_preflight_reports_only_a_build_mismatch_on_the_same_channel(self):
        for running in (self.tested, "20261029.6150930"):
            with self.subTest(running=running):
                self.palm.reset_mock()
                self.os_release.return_value = {"BUILD_ID": running}
                output = self.run_setup("--check")
                self.palm.assert_called_once()
                notice = f"Package tested on SteamOS {self.tested}. Running {running}.\n"
                self.assertEqual(
                    output,
                    (notice if self.tested != running else "")
                    + "Frame stable package preflight passed\n",
                )

    def test_setup_only_requires_the_supported_native_sockets(self):
        self.branch = "beta"
        self.verify.return_value = ("beta", self.tested)
        for self.compatibility, gates in (
            (0, ("input", "beam")),
            (3, ("beam",)),
            (4, ("input",)),
            (5, ()),
            (1, None),
            (2, None),
            (6, None),
            (-9, None),
        ):
            with self.subTest(code=self.compatibility):
                self.install.reset_mock()
                self.palm.reset_mock()
                if gates is None:
                    with self.assertRaises(subprocess.CalledProcessError):
                        self.run_setup("--unattended")
                    self.install.assert_not_called()
                    self.palm.assert_not_called()
                else:
                    self.run_setup("--unattended")
                    self.assertEqual(self.install.call_args.args[1:], ("calibration", True, gates))
                    self.palm.assert_called_once()

    def test_untested_channel_requires_interactive_consent_before_any_preflight(self):
        for branch, bundle, args, reply, tty, expected_error in (
            ("main", "beta", [], b"yes\n", True, None),
            ("preview", "beta", ["--expect-branch", "preview"], b"y\n", True, None),
            ("canary", "beta", [], b"no\n", True, None),
            ("main", "beta", [], b"\n", True, None),
            ("main", "beta", [], b"", True, None),
            ("main", "beta", [], b"yes\n", False, "interactive terminal"),
            ("main", "beta", ["--unattended"], b"yes\n", True, "interactive consent"),
            ("beta", "beta", ["--expect-branch", "main"], b"yes\n", True, "channel changed"),
            ("preview", "stable", [], b"yes\n", True, "requires the SteamOS Beta package"),
            ("", "beta", [], b"yes\n", True, "Could not identify"),
            ("bad branch", "beta", [], b"yes\n", True, "Could not identify"),
        ):
            self.branch = branch
            self.verify.return_value = (bundle, self.tested)
            self.os_release.return_value = {"BUILD_ID": "other"}
            self.install.reset_mock()
            self.calibrate.reset_mock()
            self.palm.reset_mock()
            terminal = MagicMock()
            terminal.__enter__.return_value.readline.return_value = reply
            with (
                self.subTest(branch=branch, args=args, reply=reply, tty=tty),
                patch.object(installer, "open", create=True, return_value=terminal) as tty_open,
                patch.object(sys.stdin, "isatty", return_value=tty),
            ):
                if expected_error is not None:
                    with self.assertRaisesRegex(ValueError, expected_error):
                        self.run_setup(*args)
                    tty_open.assert_not_called()
                else:
                    output = self.run_setup(*args)
                    tty_open.assert_called_once_with("/dev/tty", "r+b", buffering=0)
                    message = terminal.__enter__.return_value.write.call_args.args[0].decode()
                    self.assertIn(
                        f"SteamOS {branch.capitalize()} is untested and unsupported.", message
                    )
                    self.assertIn("Controller Utils may not work.", message)
                    self.assertIn("[y/N]", message)
                if expected_error is None and reply.strip() in (b"y", b"yes"):
                    self.assertIn(f"Package tested on SteamOS {self.tested}. Running", output)
                    self.calibrate.assert_called_once()
                    self.palm.assert_called_once()
                    self.assertEqual(
                        self.install.call_args.args[1:], ("calibration", False, ("input", "beam"))
                    )
                else:
                    self.calibrate.assert_not_called()
                    self.install.assert_not_called()
                    self.palm.assert_not_called()

    def test_check_accepts_expected_branch_without_installing(self):
        self.branch = "preview"
        self.verify.return_value = ("beta", self.tested)
        consent = self.mock("confirm_untested_channel", return_value=True)
        self.assertIn(
            "Frame preview package preflight passed",
            self.run_setup("--check", "--expect-branch", "preview"),
        )
        consent.assert_called_once_with("preview", True)
        self.install.assert_not_called()

    def test_uninstall_after_switch_to_untested_channel_does_not_prompt(self):
        self.branch = "main"
        prompt = self.mock("confirm_untested_channel")
        self.run_setup("--uninstall")
        self.uninstall.assert_called_once()
        prompt.assert_not_called()


class InstallerTransactionTest(InstallerFixture):
    def setUp(self):
        super().setUp()
        self.command = self.mock("command", side_effect=self.run_command)
        self.systemctl = self.mock("systemctl", return_value=subprocess.CompletedProcess([], 1))
        self.mock("validate_calibration")
        self.ready = self.mock("ready")
        self.stop_services = self.mock("stop_services")
        self.start_services = self.mock("start_services")
        self.registration_fails = False
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def run_command(self, *args, **kwargs):
        if args[-1] == "--prepare-registration":
            self.desktop.write_text("entry")
        if args[-1] == "--register" and self.registration_fails:
            raise RuntimeError("registration failed")
        if args[-1] == "--unregister":
            self.desktop.unlink()
        if args[:2] == ("sudo", "install"):
            args[-1].write_bytes(args[-2].read_bytes())
        if args[:2] == ("sudo", "rm"):
            for path in args[4:]:
                path.unlink(missing_ok=True)
        if args == ("sudo", str(self.updater), "--uninstall"):
            self.rule.unlink()

    def test_install_upgrade_and_uninstall_own_only_their_configuration(self):
        foreign = self.units / "steamvr.service.d/fht-camtap.conf"
        foreign.parent.mkdir(parents=True)
        foreign.write_text('[Service]\nEnvironment="LD_PRELOAD=/custom/ume.so"\n')
        original = foreign.read_bytes()
        camera_env, merged, steam, units = installer.service_files()
        installer.install(self.package, "calibration")
        self.assertIn("CONTROLLER_UTILS_CAMERA_CALIBRATION=", camera_env.read_text())
        self.assertEqual(
            steam.read_text(), f"LD_PRELOAD={self.base}/app/optical/frame_input_hook.so\n"
        )
        helper = next(path for path in units if path.suffix == ".service")
        self.assertIn("UnsetEnvironment=LD_PRELOAD", helper.read_text())
        self.assertIn(f'ExecStartPre=/usr/bin/rm -f -- "{merged}"', helper.read_text())
        self.assertTrue(all(path.read_text() == definition for path, definition in units.items()))
        self.assertFalse(merged.exists())
        merged.write_text("old merged preload")
        installer.install(self.package, "calibration")
        self.assertFalse(merged.exists())
        self.assertEqual(foreign.read_bytes(), original)
        merged.write_text("current merged preload")
        installer.uninstall(self.package)
        self.assertTrue(all(not path.exists() for path in (camera_env, merged, steam, *units)))
        self.assertEqual(foreign.read_bytes(), original)
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def test_failed_upgrade_restores_previous_app_and_service_configuration(self):
        installer.install(self.package, "original calibration")
        (self.app / "controller-utils").write_text("previous app")
        camera_env, merged, _, units = installer.service_files()
        camera_drop = next(path for path in units if path.name.endswith("camera.conf"))
        previous = f"[Service]\nEnvironmentFile=-{camera_env}\n"
        camera_drop.write_text(previous)
        helper = next(path for path in units if path.suffix == ".service")
        helper.unlink()
        merged.write_text("previous merged record")
        self.ready.side_effect = RuntimeError("beam hook failed")
        with self.assertRaisesRegex(RuntimeError, "beam hook failed"):
            installer.install(self.package, "replacement calibration")
        self.assertEqual((self.app / "controller-utils").read_text(), "previous app")
        self.assertTrue((self.base / "native-driver").is_symlink())
        self.assertEqual(camera_drop.read_text(), previous)
        self.assertFalse(helper.exists())
        self.assertEqual(merged.read_text(), "previous merged record")
        self.assertEqual(
            (self.data / "camera-calibration.json").read_text(), "original calibration"
        )

    def test_fresh_install_rolls_back_registration_failure_and_owns_its_policy(self):
        self.registration_fails = True
        with self.assertRaisesRegex(RuntimeError, "registration failed"):
            installer.install(self.package, "calibration")
        self.assertFalse(
            any(path.exists() for path in (self.rule, self.keep, self.desktop, self.app))
        )
        self.assertFalse((self.base / "native-driver").is_symlink())
        self.registration_fails = False
        installer.install(self.package, "calibration")
        self.assertTrue(all(path.is_file() for path in (self.rule, self.keep, self.desktop)))
        installer.uninstall(self.package)
        self.assertTrue(any("removedriver" in call.args for call in self.command.call_args_list))
        self.assertFalse(
            any(path.exists() for path in (self.rule, self.keep, self.desktop, self.app))
        )
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def test_uninstall_reregisters_after_stop_failure_and_preserves_original_error(self):
        installer.install(self.package, "calibration")
        self.command.reset_mock()
        original = RuntimeError("stop failed")
        self.stop_services.side_effect = [original, RuntimeError("rollback stop failed")]
        self.registration_fails = True
        with contextlib.redirect_stderr(io.StringIO()) as notice:
            with self.assertRaises(RuntimeError) as failure:
                installer.uninstall(self.package)
        self.assertIs(failure.exception, original)
        self.assertIn("rollback stop failed", notice.getvalue())
        self.assertIn("registration failed", notice.getvalue())
        self.assertEqual(
            [
                call.args[-1]
                for call in self.command.call_args_list
                if call.args[0] == self.app / "controller-utils"
            ],
            ["--unregister", "--register"],
        )
        self.assertTrue(self.app.is_dir())

    def test_uninstall_does_not_reregister_after_failed_unregister(self):
        installer.install(self.package, "calibration")
        self.command.reset_mock()
        self.stop_services.reset_mock()

        def fail(*args, **kwargs):
            if args[-1] == "--unregister":
                raise RuntimeError("unregister failed")
            return self.run_command(*args, **kwargs)

        self.command.side_effect = fail
        with self.assertRaisesRegex(RuntimeError, "unregister failed"):
            installer.uninstall(self.package)
        self.assertEqual(
            [call.args for call in self.command.call_args_list],
            [("sudo", "-v"), (self.app / "controller-utils", "--unregister")],
        )
        self.stop_services.assert_not_called()

    def test_successful_install_and_uninstall_keep_only_the_latest_backup(self):
        installer.install(self.package, "config")
        (first,) = self.base.glob("previous-frame-*")
        installer.install(self.package, "new config")
        (second,) = self.base.glob("previous-frame-*")
        self.assertFalse(first.exists())
        installer.uninstall(self.package)
        (latest,) = self.base.glob("previous-frame-*")
        self.assertFalse(second.exists())
        self.assertTrue(any(path.is_dir() for path in latest.iterdir()))

    def test_legacy_install_requires_its_ownership_checked_uninstaller(self):
        legacy = self.root / "controller-utils-maintenance.service"
        legacy.touch()
        with patch.object(installer, "LEGACY", (legacy,)):
            with self.assertRaisesRegex(ValueError, "original Controller Utils uninstaller"):
                installer.legacy_installation()

    def test_interactive_legacy_upgrade_retires_old_services_and_preserves_settings(self):
        self.mock("legacy_installation", return_value=True)
        self.systemctl.return_value = subprocess.CompletedProcess([], 0)
        self.units.mkdir()
        unit = self.units / installer.LEGACY_UNIT
        unit.write_text(installer.LEGACY_UNIT_TEXT)
        self.app.mkdir(parents=True)
        (self.app / "controller-utils").write_text("old app")
        self.data.mkdir()
        settings = self.data / "settings.json"
        settings.write_text('{"automatic_updates":false}')
        self.rule.write_text(self.rule.name)
        events = []
        self.ready.side_effect = lambda gates: events.append(("ready", gates))

        def command(*args, **kwargs):
            events.append(args)
            return self.run_command(*args, **kwargs)

        self.command.side_effect = command
        with self.assertRaisesRegex(ValueError, "administrator authorization"):
            installer.install(self.package, "calibration", unattended=True)
        self.assertFalse(events)
        installer.install(self.package, "calibration", required_gates=("input",))
        retire = ("sudo", str(self.updater), "--uninstall")
        self.assertIn(("sudo", "-v"), events)
        self.assertLess(events.index(("ready", ("input",))), events.index(retire))
        self.assertEqual(events.count(("ready", ("input",))), 2)
        self.assertTrue(self.rule.is_file() and self.keep.is_file())
        self.assertFalse(unit.exists())
        self.assertEqual((self.app / "controller-utils").read_text(), "app")
        self.assertEqual(settings.read_text(), '{"automatic_updates":false}')
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")


class BackupTransactionTest(unittest.TestCase):
    def test_identical_basenames_are_backed_up_and_restored_independently(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            first, second = base / "first/config", base / "second/config"
            transaction = installer.BackupTransaction(base)
            for path in (first, second):
                path.parent.mkdir()
                path.write_text(str(path))
                transaction.save(path)
                path.write_text("changed")
            transaction.rollback()
            self.assertEqual(first.read_text(), str(first))
            self.assertEqual(second.read_text(), str(second))

    def test_cross_device_moves_and_rollback_preserve_contents_and_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            external = base / "external"
            external.mkdir()
            path = external / "service.conf"
            path.write_text("service")
            path.chmod(0o640)
            transaction = installer.BackupTransaction(base)
            replace = os.replace

            def cross_device(source, target):
                if (external in source.parents) != (external in target.parents):
                    raise OSError(errno.EXDEV, "cross-device link")
                replace(source, target)

            with patch.object(os, "replace", side_effect=cross_device):
                transaction.save(path, move=True)
                self.assertFalse(path.exists())
                transaction.rollback()
            self.assertEqual(path.read_text(), "service")
            self.assertEqual(path.stat().st_mode & 0o777, 0o640)
            self.assertEqual(list(external.iterdir()), [path])


class CameraEnvironmentTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.optical = self.root / "optical"
        self.optical.mkdir()
        self.camera = self.optical / "frame_camera_hook.so"
        self.input = self.optical / "frame_input_hook.so"
        self.camtap = self.root / "libfht_camtap.so"
        self.other = self.root / "other.so"
        self.output = self.root / "camera-hook-merged.env"
        for path in (self.camera, self.input, self.camtap, self.other):
            path.touch()

    def test_reads_resolved_systemd_registration_not_process_environment(self):
        with (
            patch.dict("os.environ", {"LD_PRELOAD": "/leftover/old.so"}),
            patch(
                "subprocess.check_output",
                return_value=json.dumps(
                    {"type": "as", "data": ["X=y", f"LD_PRELOAD={self.camtap}"]}
                ),
            ) as query,
        ):
            self.assertEqual(camera.registered_preloads(), str(self.camtap))
        self.assertEqual(
            query.call_args.args[0][-3:],
            [
                "/org/freedesktop/systemd1/unit/steamvr_2eservice",
                "org.freedesktop.systemd1.Service",
                "Environment",
            ],
        )

    def test_registered_preloads_keep_their_order_and_exclude_missing_or_unsafe_paths(self):
        alias = self.root / "alias.so"
        alias.symlink_to(self.camtap)
        paths = camera.preload_list(
            f"{self.input} {alias}:{self.other}:{self.camtap}:{self.camera}"
            f":{self.root / 'missing.so'}:relative.so:$LIB:./local.so:{self.optical}",
            self.optical,
        )
        self.assertEqual(paths, [alias, self.other, self.camera, self.input])

    def test_register_after_install_then_disable_remove_and_restore(self):
        with patch.object(camera, "registered_preloads") as setting:
            for preload, expected in (
                ("", False),
                (str(self.camtap), True),
                ("", False),
                (str(self.camtap), True),
            ):
                setting.return_value = preload
                camera.refresh(self.optical, self.output)
                self.assertEqual(self.output.exists(), expected)
                if expected:
                    self.assertEqual(
                        self.output.read_text(),
                        f"LD_PRELOAD={self.camtap}:{self.camera}:{self.input}\n",
                    )
            self.camtap.unlink()
            camera.refresh(self.optical, self.output)
            self.assertFalse(self.output.exists())

    def test_failed_registration_lookup_cannot_leave_preloads_from_a_previous_start(self):
        self.output.write_text(f"LD_PRELOAD={self.camtap}")
        with (
            patch("subprocess.check_output", return_value='{"type":"s","data":"invalid"}'),
            self.assertRaisesRegex(ValueError, "Invalid SteamVR"),
        ):
            camera.refresh(self.optical, self.output)
        self.assertFalse(self.output.exists())
