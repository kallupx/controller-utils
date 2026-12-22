import contextlib
import errno
import io
import json
import os
import shutil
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
        self.units, self.desktop, self.updater, self.package = (
            self.root / name for name in ("systemd", "app.desktop", "legacy-updater", "package")
        )
        self.rule = self.root / "70-controller-utils.rules"
        self.keep = self.root / "controller-utils-frame.conf"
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

    def assert_paths(self, paths, exists):
        self.assertEqual({path for path in paths if path.exists()}, set(paths) if exists else set())


class InstallerServicesTest(InstallerFixture):
    def test_service_start_retries_a_pending_stop(self):
        refused = subprocess.CompletedProcess(["systemctl"], 4, "", "Start refused")
        inactive = subprocess.CompletedProcess(["systemctl"], 0, "inactive", "")
        systemctl = self.mock("systemctl", side_effect=[refused, inactive, inactive])
        self.enterContext(patch("time.sleep"))
        installer.start_service("steamvr.service")
        systemctl.side_effect = [refused, subprocess.CompletedProcess([], 0, "failed")]
        with contextlib.redirect_stderr(io.StringIO()) as notice:
            with self.assertRaises(subprocess.CalledProcessError):
                installer.start_service("steamvr.service")
        self.assertIn("Start refused", notice.getvalue())

    def test_service_start_accepts_a_replacement_job(self):
        result = subprocess.CompletedProcess
        self.mock(
            "systemctl",
            side_effect=[result([], 1), result([], 0, "activating"), result([], 0, "active")],
        )
        with patch("time.sleep"):
            installer.start_service("steamvr.service")

    def test_steamvr_retries_a_failed_dependency_once(self):
        dependency = subprocess.CompletedProcess(["systemctl"], 1, "", "Dependency failed")
        inactive = subprocess.CompletedProcess(["systemctl"], 0, "inactive")
        started = subprocess.CompletedProcess(["systemctl"], 0)
        systemctl = self.mock("systemctl", side_effect=[dependency, inactive, started])
        with patch("time.sleep") as delay:
            installer.start_service("steamvr.service")
            delay.assert_called_once_with(2)
        systemctl.side_effect = [dependency, inactive, dependency, inactive]
        with (
            patch("time.sleep") as delay,
            contextlib.redirect_stderr(io.StringIO()) as notice,
            self.assertRaises(subprocess.CalledProcessError),
        ):
            installer.start_service("steamvr.service")
        delay.assert_called_once_with(2)
        self.assertIn("Dependency failed", notice.getvalue())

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
                patch.object(installer, "camera_device_warning", return_value=warning),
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
            with (
                self.assertRaisesRegex(RuntimeError, "Another Controller Utils setup"),
                installer.setup_lock(self.root),
            ):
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
        self.run_command = self.mock("command", side_effect=self.command)
        self.enterContext(patch("os.geteuid", return_value=1000))
        self.enterContext(patch("platform.machine", return_value="aarch64"))
        self.branch_command = self.enterContext(
            patch("subprocess.check_output", side_effect=lambda *a, **kw: self.branch)
        )
        self.palm = self.enterContext(patch("subprocess.run"))

    def command(self, *args, **kwargs):
        if args[-1] == "tracked-variant":
            return subprocess.CompletedProcess(args, 0, "vr")
        return subprocess.CompletedProcess(
            args, 0 if args[1:] == ("--check-calibration", "-") else self.compatibility
        )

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
            for mock in (self.install, self.calibrate, self.palm):
                mock.reset_mock()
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
                    for text in (
                        f"SteamOS {branch.capitalize()} is untested and unsupported.",
                        "Controller Utils may not work.",
                        "[y/N]",
                    ):
                        self.assertIn(text, message)
                if expected_error is None and reply.strip() in (b"y", b"yes"):
                    self.assertIn(f"Package tested on SteamOS {self.tested}. Running", output)
                    self.calibrate.assert_called_once()
                    self.palm.assert_called_once()
                    self.assertEqual(
                        self.install.call_args.args[1:], ("calibration", False, ("input", "beam"))
                    )
                else:
                    for mock in (self.calibrate, self.install, self.palm):
                        mock.assert_not_called()

    def test_check_accepts_expected_branch_without_installing(self):
        self.branch = "preview"
        self.verify.return_value = ("beta", self.tested)
        consent = self.mock("confirm_untested_channel", return_value=True)
        self.assertIn(
            "Frame preview package preflight passed",
            self.run_setup("--check", "--expect-branch", "preview"),
        )
        consent.assert_called_once_with("preview", True)
        worker = ROOT / "packaging/app/optical/frame_optical_worker"
        self.run_command.assert_any_call(worker, "--check-calibration", "-", input="calibration")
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
        self.mock("start_services")
        self.registration_fails = False
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def apply(self, config="calibration", **options):
        installer.install(self.package, config, **options)

    def remove(self):
        installer.uninstall(self.package)

    def run_command(self, *args, **kwargs):
        operation = args[-1]
        if operation == "--prepare-registration":
            self.desktop.write_text("entry")
        elif operation == "--register" and self.registration_fails:
            raise RuntimeError("registration failed")
        elif operation == "--unregister":
            self.desktop.unlink()
        elif args[:2] == ("sudo", "install"):
            args[-1].write_bytes(args[-2].read_bytes())
        elif args[:2] == ("sudo", "rm"):
            for path in args[4:]:
                path.unlink(missing_ok=True)
        elif args == ("sudo", str(self.updater), "--uninstall"):
            self.rule.unlink()

    def test_install_upgrade_and_uninstall_own_only_their_configuration(self):
        foreign = self.units / "steamvr.service.d/fht-camtap.conf"
        foreign.parent.mkdir(parents=True)
        foreign.write_text('[Service]\nEnvironment="LD_PRELOAD=/custom/ume.so"\n')
        original = foreign.read_bytes()
        camera_env, merged, steam, units = installer.service_files()
        self.apply()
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
        self.apply()
        self.assertFalse(merged.exists())
        self.assertEqual(foreign.read_bytes(), original)
        merged.write_text("current merged preload")
        self.remove()
        self.assert_paths((camera_env, merged, steam, *units), False)
        self.assertEqual(foreign.read_bytes(), original)
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def test_failed_upgrade_restores_previous_app_and_service_configuration(self):
        self.apply("original calibration")
        camera_env, merged, _, units = installer.service_files()
        previous = {
            self.app / "controller-utils": "previous app",
            next(
                path for path in units if path.name.endswith("camera.conf")
            ): f"[Service]\nEnvironmentFile=-{camera_env}\n",
            merged: "previous merged record",
        }
        for path, contents in previous.items():
            path.write_text(contents)
        helper = next(path for path in units if path.suffix == ".service")
        helper.unlink()
        self.ready.side_effect = RuntimeError("beam hook failed")
        with self.assertRaisesRegex(RuntimeError, "beam hook failed"):
            self.apply("replacement calibration")
        previous[self.data / "camera-calibration.json"] = "original calibration"
        self.assertEqual({path: path.read_text() for path in previous}, previous)
        self.assertTrue((self.base / "native-driver").is_symlink())
        self.assertFalse(helper.exists())

    def test_fresh_install_rolls_back_registration_failure_and_owns_its_policy(self):
        self.registration_fails = True
        self.assertRaisesRegex(RuntimeError, "registration failed", self.apply)
        self.assert_paths((self.rule, self.keep, self.desktop, self.app), False)
        self.assertFalse((self.base / "native-driver").is_symlink())
        self.registration_fails = False
        self.apply()
        self.assertTrue(all(path.is_file() for path in (self.rule, self.keep, self.desktop)))
        self.remove()
        self.assertTrue(any("removedriver" in call.args for call in self.command.call_args_list))
        self.assert_paths((self.rule, self.keep, self.desktop, self.app), False)
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def test_uninstall_reregisters_after_stop_failure_and_preserves_original_error(self):
        self.apply()
        self.command.reset_mock()
        original = RuntimeError("stop failed")
        self.stop_services.side_effect = [original, RuntimeError("rollback stop failed")]
        self.registration_fails = True
        with (
            contextlib.redirect_stderr(io.StringIO()) as notice,
            self.assertRaises(RuntimeError) as failure,
        ):
            self.remove()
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
        self.apply()
        self.command.reset_mock()
        self.stop_services.reset_mock()

        def fail(*args, **kwargs):
            if args[-1] == "--unregister":
                raise RuntimeError("unregister failed")
            return self.run_command(*args, **kwargs)

        self.command.side_effect = fail
        self.assertRaisesRegex(RuntimeError, "unregister failed", installer.uninstall, self.package)
        self.assertEqual(
            [call.args for call in self.command.call_args_list],
            [("sudo", "-v"), (self.app / "controller-utils", "--unregister")],
        )
        self.stop_services.assert_not_called()

    def test_successful_install_and_uninstall_keep_only_the_latest_backup(self):
        self.apply("config")
        (first,) = self.base.glob("previous-frame-*")
        self.apply("new config")
        (second,) = self.base.glob("previous-frame-*")
        self.assertFalse(first.exists())
        self.remove()
        (latest,) = self.base.glob("previous-frame-*")
        self.assertFalse(second.exists())
        self.assertTrue(any(path.is_dir() for path in latest.iterdir()))

    def test_legacy_install_requires_its_ownership_checked_uninstaller(self):
        legacy = self.root / "controller-utils-maintenance.service"
        legacy.touch()
        self.mock("LEGACY", new=(legacy,))
        self.assertRaisesRegex(
            ValueError, "original Controller Utils uninstaller", installer.legacy_installation
        )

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
            self.apply(unattended=True)
        self.assertFalse(events)
        self.apply(required_gates=("input",))
        retire = ("sudo", str(self.updater), "--uninstall")
        self.assertIn(("sudo", "-v"), events)
        self.assertLess(events.index(("ready", ("input",))), events.index(retire))
        self.assertEqual(events.count(("ready", ("input",))), 2)
        self.assertTrue(self.rule.is_file() and self.keep.is_file())
        self.assertFalse(unit.exists())
        self.assertEqual((self.app / "controller-utils").read_text(), "app")
        self.assertEqual(settings.read_text(), '{"automatic_updates":false}')
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def legacy_remnant_paths(self, root):
        app_dir = root / "var/lib/controller-utils"
        cache_dir = root / "var/lib/controller-utils-updates"
        tracking_dir = root / "var/lib/controllertracking"
        tracking_home = root / "home-controllertracking"
        service = root / "etc/systemd/system/controller-utils-maintenance.service"
        wants_link = (
            root
            / "etc/systemd/system/multi-user.target.wants"
            / "controller-utils-maintenance.service"
        )
        legacy_keep = root / "etc/atomic-update.conf.d/controller-utils.conf"
        sudoers = root / "etc/sudoers.d/zz-controller-utils-updater"
        updater = app_dir / "controller-utils-updater"
        return {
            "LEGACY_OWNER": os.getuid(),
            "LEGACY_APP_DIR": app_dir,
            "LEGACY_CACHE_DIR": cache_dir,
            "LEGACY_TRACKING_DIR": tracking_dir,
            "LEGACY_TRACKING_HOME": tracking_home,
            "LEGACY_MAINTENANCE_SERVICE": service,
            "LEGACY_MAINTENANCE_LINK": wants_link,
            "LEGACY_KEEP": legacy_keep,
            "LEGACY_SUDOERS": sudoers,
            "LEGACY_UPDATER": updater,
            "LEGACY": (app_dir, cache_dir, tracking_dir, service, wants_link, legacy_keep),
        }

    def test_legacy_remnants_are_verified_and_cleaned_during_interactive_install(self):
        for full_remnants in (False, True):
            with (
                self.subTest(full_remnants=full_remnants),
                tempfile.TemporaryDirectory() as directory,
            ):
                root = Path(directory).resolve()
                base, package = root / "installed", root / "package"
                rule = root / "70-controller-utils.rules"
                keep = root / "controller-utils-frame.conf"
                units = root / "systemd"
                desktop = root / "app.desktop"
                units.mkdir()
                (package / "app/native-driver").mkdir(parents=True)
                (package / "app/controller-utils").write_text("new app")
                (package / "controller-utils").write_text("launcher")
                for path in (rule, keep):
                    (package / path.name).write_text(path.name)

                patches = {
                    "BASE": base,
                    "UNITS": units,
                    "DESKTOP": desktop,
                    "RULE": rule,
                    "KEEP": keep,
                    **self.legacy_remnant_paths(root),
                }
                app_dir = patches["LEGACY_APP_DIR"]
                cache_dir = patches["LEGACY_CACHE_DIR"]
                tracking_dir = patches["LEGACY_TRACKING_DIR"]
                service = patches["LEGACY_MAINTENANCE_SERVICE"]
                wants_link = patches["LEGACY_MAINTENANCE_LINK"]
                legacy_keep = patches["LEGACY_KEEP"]
                sudoers = patches["LEGACY_SUDOERS"]

                cache_dir.mkdir(parents=True, mode=0o700)
                (cache_dir / "update.lock").touch()
                if full_remnants:
                    app_dir.mkdir(parents=True, mode=0o755)
                    tracking_dir.mkdir(parents=True, mode=0o755)
                    service.parent.mkdir(parents=True, exist_ok=True)
                    service.write_bytes(installer.LEGACY_MAINTENANCE_SERVICES[0])
                    service.chmod(0o644)
                    wants_link.parent.mkdir(parents=True, exist_ok=True)
                    wants_link.symlink_to("../controller-utils-maintenance.service")
                    legacy_keep.parent.mkdir(parents=True, exist_ok=True)
                    legacy_keep.write_bytes(installer.LEGACY_KEEP_BYTES)
                    legacy_keep.chmod(0o644)
                    sudoers.parent.mkdir(parents=True, exist_ok=True)
                    sudoers.write_text(installer.LEGACY_SUDOERS_TEXTS[0])
                    sudoers.chmod(0o440)
                    rule.write_text(rule.name)
                    (units / installer.LEGACY_UNIT).write_text(installer.LEGACY_UNIT_TEXTS[1])

                calls = []
                self.ready.side_effect = lambda gates: calls.append(("ready", gates))

                def command(*args, **kwargs):
                    calls.append(args)
                    if args[-1] == "--prepare-registration":
                        desktop.write_text("entry")
                    elif args[:2] == ("sudo", sys.executable):
                        return subprocess.run(
                            args[1:],
                            check=kwargs.get("check", True),
                            text=True,
                            capture_output=kwargs.get("capture", False),
                        )
                    elif args[:2] == ("sudo", "install"):
                        args[-1].write_bytes(args[-2].read_bytes())
                    elif args[:3] == ("sudo", "rm", "-f"):
                        for path in args[4:]:
                            path.unlink(missing_ok=True)
                    elif args[:3] == ("sudo", "rm", "-rf"):
                        for path in args[4:]:
                            shutil.rmtree(path, ignore_errors=True)
                    return subprocess.CompletedProcess(args, 0)

                self.command.side_effect = command
                with patch.multiple(installer, **patches):
                    with self.assertRaisesRegex(ValueError, "administrator authorization"):
                        installer.install(package, "calibration", unattended=True)
                    self.assertFalse(calls)
                    installer.install(package, "calibration", required_gates=("input",))

                self.assertIn(("sudo", "-v"), calls)
                self.assertEqual(calls.count(("ready", ("input",))), 1)
                self.assertFalse(cache_dir.exists())
                self.assertTrue(rule.is_file() and keep.is_file())
                receipt = json.loads((base / "app-data/frame-policies.json").read_text())
                self.assertEqual(receipt, sorted([rule.name, keep.name]))
                if full_remnants:
                    for path in (app_dir, tracking_dir, service, wants_link, legacy_keep):
                        self.assertFalse(path.exists() or path.is_symlink())
                    self.assertFalse(sudoers.exists())
                    self.assertFalse((units / installer.LEGACY_UNIT).exists())
                    self.assertIn(("sudo", "systemctl", "daemon-reload"), calls)
                else:
                    self.assertNotIn(("sudo", "systemctl", "daemon-reload"), calls)

    def test_legacy_remnants_validation_rejects_tampered_paths_and_active_controllertracking(self):
        root = self.root.resolve()
        patches = self.legacy_remnant_paths(root)
        app_dir = patches["LEGACY_APP_DIR"]
        cache_dir = patches["LEGACY_CACHE_DIR"]
        tracking_dir = patches["LEGACY_TRACKING_DIR"]
        tracking_home = patches["LEGACY_TRACKING_HOME"]
        service = patches["LEGACY_MAINTENANCE_SERVICE"]
        wants_link = patches["LEGACY_MAINTENANCE_LINK"]
        legacy_keep = patches["LEGACY_KEEP"]
        sudoers = patches["LEGACY_SUDOERS"]
        updater = patches["LEGACY_UPDATER"]

        def run_sudo(*args, **kwargs):
            self.assertEqual(args[:2], ("sudo", sys.executable))
            return subprocess.run(
                args[1:],
                check=kwargs.get("check", True),
                text=True,
                capture_output=kwargs.get("capture", False),
            )

        self.command.side_effect = run_sudo
        with patch.multiple(installer, **patches):
            self.assertFalse(installer.legacy_installation())

            tracking_dir.mkdir(parents=True, mode=0o755)
            (tracking_home / "app").mkdir(parents=True)
            with self.assertRaisesRegex(ValueError, "Uninstall the previous version first"):
                installer.legacy_installation()
            shutil.rmtree(tracking_home)
            shutil.rmtree(tracking_dir)

            cache_dir.mkdir(parents=True, mode=0o700)
            if os.getuid() != 0:
                with (
                    patch.object(installer, "LEGACY_OWNER", 0),
                    self.assertRaisesRegex(ValueError, str(cache_dir)),
                ):
                    installer.legacy_installation()
            cache_dir.chmod(0o775)
            with self.assertRaisesRegex(ValueError, str(cache_dir)):
                installer.legacy_installation()
            shutil.rmtree(cache_dir)

            app_dir.parent.mkdir(parents=True, exist_ok=True)
            app_dir.symlink_to(root)
            with self.assertRaisesRegex(ValueError, str(app_dir)):
                installer.legacy_installation()
            app_dir.unlink()

            app_dir.mkdir(parents=True, mode=0o755)
            updater.symlink_to("/bin/true")
            with self.assertRaisesRegex(ValueError, "uninstaller is missing"):
                installer.legacy_installation()
            updater.unlink()
            updater.write_text("fake")
            updater.chmod(0o755)
            if os.getuid() != 0:
                with (
                    patch.object(installer, "LEGACY_OWNER", 0),
                    self.assertRaisesRegex(ValueError, "not root-owned"),
                ):
                    installer.legacy_installation()
            shutil.rmtree(app_dir)

            service.parent.mkdir(parents=True, exist_ok=True)
            service.write_text("[Unit]\nDescription=Other\n")
            service.chmod(0o644)
            with self.assertRaisesRegex(ValueError, str(service)):
                installer.legacy_installation()
            service.unlink()

            wants_link.parent.mkdir(parents=True, exist_ok=True)
            wants_link.symlink_to("../other.service")
            with self.assertRaisesRegex(ValueError, str(wants_link)):
                installer.legacy_installation()
            wants_link.unlink()

            legacy_keep.parent.mkdir(parents=True, exist_ok=True)
            legacy_keep.write_text("/etc/other\n")
            legacy_keep.chmod(0o644)
            with self.assertRaisesRegex(ValueError, str(legacy_keep)):
                installer.legacy_installation()
            legacy_keep.unlink()

            self.assertFalse(installer.inspect_legacy_sudoers())
            sudoers.parent.mkdir(parents=True, exist_ok=True)
            for valid in installer.LEGACY_SUDOERS_TEXTS:
                sudoers.write_text(valid)
                sudoers.chmod(0o440)
                self.assertTrue(installer.inspect_legacy_sudoers())
                sudoers.chmod(0o644)
            for bad_bytes, mode in (
                (b"", 0o440),
                (b"steamos ALL=(root) NOPASSWD: ALL\n", 0o440),
                (b"\xff\xfe", 0o440),
                (installer.LEGACY_SUDOERS_TEXTS[0].encode(), 0o664),
            ):
                sudoers.write_bytes(bad_bytes)
                sudoers.chmod(mode)
                with self.assertRaisesRegex(ValueError, str(sudoers)):
                    installer.inspect_legacy_sudoers()
                sudoers.chmod(0o644)
            if os.getuid() != 0:
                sudoers.write_text(installer.LEGACY_SUDOERS_TEXTS[0])
                sudoers.chmod(0o440)
                with (
                    patch.object(installer, "LEGACY_OWNER", 0),
                    self.assertRaisesRegex(ValueError, str(sudoers)),
                ):
                    installer.inspect_legacy_sudoers()
                sudoers.chmod(0o644)
            sudoers.unlink()
            sudoers.symlink_to("/etc/passwd")
            with self.assertRaisesRegex(ValueError, str(sudoers)):
                installer.inspect_legacy_sudoers()

    def test_tampered_legacy_sudoers_aborts_before_stopping_services(self):
        patches = self.legacy_remnant_paths(self.root.resolve())
        cache_dir = patches["LEGACY_CACHE_DIR"]
        sudoers = patches["LEGACY_SUDOERS"]
        cache_dir.mkdir(parents=True, mode=0o700)
        sudoers.parent.mkdir(parents=True)
        sudoers.write_text("steamos ALL=(root) NOPASSWD: ALL\n")
        sudoers.chmod(0o440)

        def command(*args, **kwargs):
            if args[:2] == ("sudo", sys.executable):
                return subprocess.run(
                    args[1:],
                    check=kwargs.get("check", True),
                    text=True,
                    capture_output=kwargs.get("capture", False),
                )
            return subprocess.CompletedProcess(args, 0)

        self.command.side_effect = command
        with (
            patch.multiple(installer, **patches),
            self.assertRaisesRegex(ValueError, str(sudoers)),
        ):
            self.apply()
        self.stop_services.assert_not_called()
        self.systemctl.assert_not_called()
        self.assertTrue(cache_dir.exists())
        self.assertFalse(self.app.exists())


class BackupTransactionTest(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.transaction = installer.BackupTransaction(self.base)

    def test_identical_basenames_are_backed_up_and_restored_independently(self):
        first, second = self.base / "first/config", self.base / "second/config"
        for path in (first, second):
            path.parent.mkdir()
            path.write_text(str(path))
            self.transaction.save(path)
            path.write_text("changed")
        self.transaction.rollback()
        self.assertEqual(first.read_text(), str(first))
        self.assertEqual(second.read_text(), str(second))

    def test_cross_device_moves_and_rollback_preserve_contents_and_mode(self):
        external = self.base / "external"
        external.mkdir()
        path = external / "service.conf"
        path.write_text("service")
        path.chmod(0o640)
        replace = os.replace

        def cross_device(source, target):
            if (external in source.parents) != (external in target.parents):
                raise OSError(errno.EXDEV, "cross-device link")
            replace(source, target)

        with patch.object(os, "replace", side_effect=cross_device):
            self.transaction.save(path, move=True)
            self.assertFalse(path.exists())
            self.transaction.rollback()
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
        response = json.dumps({"type": "as", "data": ["X=y", f"LD_PRELOAD={self.camtap}"]})
        with (
            patch.dict("os.environ", {"LD_PRELOAD": "/leftover/old.so"}),
            patch("subprocess.check_output", return_value=response) as query,
        ):
            self.assertEqual(camera.registered_preloads(), str(self.camtap))
        unit = "/org/freedesktop/systemd1/unit/steamvr_2eservice"
        self.assertEqual(
            query.call_args.args[0][-3:], [unit, "org.freedesktop.systemd1.Service", "Environment"]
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
        merged = f"LD_PRELOAD={self.camtap}:{self.camera}:{self.input}\n"
        with patch.object(camera, "registered_preloads") as setting:
            for enabled in (False, True, False, True):
                setting.return_value = str(self.camtap) if enabled else ""
                camera.refresh(self.optical, self.output)
                self.assertEqual(self.output.exists(), enabled)
                if enabled:
                    self.assertEqual(self.output.read_text(), merged)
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
