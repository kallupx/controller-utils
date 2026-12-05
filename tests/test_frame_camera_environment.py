import json
import runpy
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
CAMERA = runpy.run_path(str(ROOT / "packaging/frame_camera_environment.py"))
INSTALLER = runpy.run_path(str(ROOT / "packaging/frame_install.py"))


class CameraEnvironmentTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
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
        registered = CAMERA["registered_preloads"]
        with (
            patch.dict("os.environ", {"LD_PRELOAD": "/leftover/old.so"}),
            patch(
                "subprocess.check_output",
                return_value=json.dumps(
                    {"type": "as", "data": ["X=y", f"LD_PRELOAD={self.camtap}"]}
                ),
            ) as query,
        ):
            self.assertEqual(registered(), str(self.camtap))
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
        paths = CAMERA["preload_list"](
            f"{self.input} {alias}:{self.other}:{self.camtap}:{self.camera}"
            f":{self.root / 'missing.so'}:relative.so:$LIB:./local.so:{self.optical}",
            self.optical,
        )
        self.assertEqual(paths, [alias, self.other, self.camera, self.input])

    def test_register_after_install_then_disable_remove_and_restore(self):
        refresh = CAMERA["refresh"]
        setting = Mock()
        with patch.dict(refresh.__globals__, registered_preloads=setting):
            for preload, expected in (
                ("", False),
                (str(self.camtap), True),
                ("", False),
                (str(self.camtap), True),
            ):
                setting.return_value = preload
                refresh(self.optical, self.output)
                self.assertEqual(self.output.exists(), expected)
                if expected:
                    self.assertEqual(
                        self.output.read_text(),
                        f"LD_PRELOAD={self.camtap}:{self.camera}:{self.input}\n",
                    )
            self.camtap.unlink()
            refresh(self.optical, self.output)
            self.assertFalse(self.output.exists())

    def test_failed_registration_lookup_cannot_leave_preloads_from_a_previous_start(self):
        refresh = CAMERA["refresh"]
        self.output.write_text(f"LD_PRELOAD={self.camtap}")
        with (
            patch("subprocess.check_output", return_value='{"type":"s","data":"invalid"}'),
            self.assertRaisesRegex(ValueError, "Invalid SteamVR"),
        ):
            refresh(self.optical, self.output)
        self.assertFalse(self.output.exists())


class CameraEnvironmentInstallTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.base = self.root / "base"
        self.data = self.base / "app-data"
        self.units = self.root / "units"
        self.package = self.root / "package"
        (self.package / "app/native-driver").mkdir(parents=True)
        (self.package / "app/frame_camera_environment.py").write_text("helper fixture")
        (self.package / "controller-utils").write_text("launcher fixture")
        self.foreign = self.units / "steamvr.service.d/fht-camtap.conf"
        self.foreign.parent.mkdir(parents=True)
        self.foreign.write_text('[Service]\nEnvironment="LD_PRELOAD=/custom/ume.so"\n')
        self.foreign_content = self.foreign.read_bytes()
        self.ready = Mock()
        self.systemctl = Mock(return_value=subprocess.CompletedProcess([], 1))
        self.enterContext(
            patch.dict(
                INSTALLER["install"].__globals__,
                BASE=self.base,
                UNITS=self.units,
                DESKTOP=self.root / "app.desktop",
                systemctl=self.systemctl,
                validate_calibration=Mock(),
                policy_sources=lambda _: {},
                legacy_installation=lambda: False,
                command=Mock(),
                stop_services=Mock(),
                start_services=Mock(),
                ready=self.ready,
            )
        )

    def test_install_upgrade_and_uninstall_own_only_their_configuration(self):
        install = INSTALLER["install"]
        camera, merged, steam, units = INSTALLER["service_files"]()
        install(self.package, "calibration")
        self.assertIn("CONTROLLER_UTILS_CAMERA_CALIBRATION=", camera.read_text())
        self.assertEqual(
            steam.read_text(), f"LD_PRELOAD={self.base}/app/optical/frame_input_hook.so\n"
        )
        helper = next(path for path in units if path.suffix == ".service")
        self.assertIn("UnsetEnvironment=LD_PRELOAD", helper.read_text())
        self.assertIn(f'ExecStartPre=/usr/bin/rm -f -- "{merged}"', helper.read_text())
        self.assertTrue(all(path.read_text() == definition for path, definition in units.items()))
        self.assertFalse(merged.exists())
        merged.write_text("old merged preload")
        install(self.package, "calibration")
        self.assertFalse(merged.exists())
        self.assertEqual(self.foreign.read_bytes(), self.foreign_content)
        merged.write_text("current merged preload")
        INSTALLER["uninstall"](self.package)
        self.assertTrue(all(not path.exists() for path in [camera, merged, steam, *units]))
        self.assertEqual(self.foreign.read_bytes(), self.foreign_content)
        self.assertEqual((self.data / "camera-calibration.json").read_text(), "calibration")

    def test_failed_upgrade_restores_previous_steamvr_service_configuration(self):
        install = INSTALLER["install"]
        camera, merged, steam, units = INSTALLER["service_files"]()
        install(self.package, "original calibration")
        camera_drop = next(path for path in units if path.name.endswith("camera.conf"))
        previous = f"[Service]\nEnvironmentFile=-{camera}\n"
        camera_drop.write_text(previous)
        helper = next(path for path in units if path.suffix == ".service")
        helper.unlink()
        merged.write_text("previous merged record")
        self.ready.side_effect = RuntimeError("SteamVR did not start")
        with self.assertRaisesRegex(RuntimeError, "did not start"):
            install(self.package, "replacement calibration")
        self.assertEqual(camera_drop.read_text(), previous)
        self.assertFalse(helper.exists())
        self.assertEqual(merged.read_text(), "previous merged record")
        self.assertEqual(
            (self.data / "camera-calibration.json").read_text(), "original calibration"
        )
        self.assertEqual(self.foreign.read_bytes(), self.foreign_content)
