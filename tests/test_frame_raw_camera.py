import array
import fcntl
import json
import os
import socket
import sys
import tempfile
import unittest
from concurrent.futures import Future
from contextlib import nullcontext
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

try:
    import numpy as np
except ImportError:
    np = None


@unittest.skipUnless(np is not None, "Frame raw camera tests need NumPy")
class RawCameraTest(unittest.TestCase):
    def setUp(self):
        with patch.object(
            sys, "path", [str(Path(__file__).resolve().parents[1] / "tools"), *sys.path]
        ):
            import frame_camera_worker as worker
            import frame_raw_camera as raw
        self.worker = worker
        self.raw = raw
        self.sender, self.receiver = socket.socketpair(type=socket.SOCK_SEQPACKET)
        self.addCleanup(self.sender.close)
        self.addCleanup(self.receiver.close)
        self.cameras = {"left": SimpleNamespace(shape=(2, 3))}
        self.fd = os.memfd_create("synthetic-camera", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
        self.addCleanup(os.close, self.fd)
        os.write(self.fd, bytes([1, 2, 3, 0, 4, 5, 6, 0]))

    def send(self, seq=1, stride=4, *, peer=None, exposure="ir", timestamp=1.0):
        header = {"seq": seq, "time": timestamp, "exposure": exposure, "views": [["left", stride]]}
        (peer or self.sender).sendmsg(
            [json.dumps(header).encode()],
            [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [self.fd]))],
        )

    def tracking(self):
        worker = self.worker
        head = np.column_stack([np.eye(3), np.zeros(3)])
        with patch.object(
            worker, "PalmBootstrap", return_value=SimpleNamespace(head=head, streak=0)
        ):
            return worker.CameraTracking(dict.fromkeys(("left", "right", "top", "bottom")), {})

    def run_worker(self, track, parent, wait, clock, *, stamp=1, recording=False, cache=None):
        worker = self.worker
        debug, emit = Mock(), Mock()
        debug.capture.return_value = ("1", recording, 0)
        feed = self.receiver, self.cameras, {}, 1, cache or self.raw.BufferCache()
        with patch.multiple(
            worker,
            Parent=lambda: parent,
            signal=Mock(),
            camera_feed=lambda *_: nullcontext(feed),
            CameraTracking=lambda *_: track,
            select=SimpleNamespace(select=wait),
            time=SimpleNamespace(monotonic=clock),
            raw_time=lambda: stamp,
            frame_debug=debug,
            emit=emit,
        ):
            worker.main("HEADSET")
        return emit, debug

    def test_borrow_then_release(self):
        fcntl.fcntl(self.fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK)
        self.send()

        def consume(kind, t, images):
            self.assertEqual((kind, t), (38, 1.0))
            self.assertFalse(images["left"].flags.writeable)
            np.testing.assert_array_equal(images["left"], [[1, 2, 3], [4, 5, 6]])
            return ["seen"]

        self.assertEqual(self.raw.frame(self.receiver, self.cameras, 0, consume), (1, ["seen"]))
        self.assertEqual(json.loads(self.sender.recv(100)), {"release": 1})
        self.send()
        with self.assertRaisesRegex(ValueError, "Invalid raw camera group"):
            self.raw.frame(self.receiver, self.cameras, 1, consume)

    def test_require_stable_memory_and_valid_shape(self):
        self.send()
        with self.assertRaisesRegex(ValueError, "Unsealed"):
            self.raw.frame(self.receiver, self.cameras, 0, None)
        self.send(stride=5)
        with self.assertRaisesRegex(ValueError, "too short"):
            self.raw.frame(self.receiver, self.cameras, 0, None)

    def test_wrong_headset(self):
        self.sender.send(
            json.dumps({"version": 1, "device": {"device_serial_number": "different"}}).encode()
        )
        with self.assertRaisesRegex(ValueError, "does not match"):
            self.raw.calibration(self.receiver, "HEADSET")

    def test_full_backlog_then_delayed_camera_calibration(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener,
        ):
            path = directory + "/camera.sock"
            listener.bind(path)
            listener.listen(0)
            listener.settimeout(1)
            with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as abandoned:
                abandoned.connect(path)
            fcntl.fcntl(self.fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK)
            polls = 0
            live = None

            def poll(track):
                nonlocal polls, live
                polls += 1
                self.assertLess(polls, 16)
                if polls == 2:
                    listener.accept()[0].close()  # Make room for the worker.
                if polls == 4:
                    listener.accept()[0].close()  # Provider restarted before its handshake.
                if polls == 6:
                    with listener.accept()[0] as peer:
                        peer.sendall(b'{"version":1}')
                if polls == 9:
                    live = listener.accept()[0]
                    self.addCleanup(live.close)
                    live.settimeout(1)
                    live.sendall(b'{"version":1}')
                    self.send(1, peer=live, exposure="scene")
                    self.send(2, peer=live, timestamp=0.5)
                    self.send(3, peer=live)
                return True

            with (
                patch.object(self.raw, "address", return_value=path),
                patch.object(self.worker, "raw_time", return_value=1),
                patch.object(
                    self.worker.time, "monotonic", side_effect=lambda: 6 if polls >= 12 else 0
                ),
                patch.object(self.worker.frame_debug, "record") as record,
                patch.object(self.worker, "emit"),
                patch.object(self.worker, "camera_device_warning", return_value=None),
                patch.object(
                    self.raw, "parse_calibration", return_value=(self.cameras, "config")
                ) as parse,
                self.worker.camera_feed("HEADSET", SimpleNamespace(poll=poll)) as feed,
            ):
                self.assertEqual(feed[1:4], (self.cameras, "config", 3))
                self.assertEqual(
                    [json.loads(live.recv(64))["release"] for _ in range(3)], [1, 2, 3]
                )
            self.assertEqual(parse.call_count, 2)
            parse.assert_called_with({"version": 1}, "HEADSET")
            record.assert_any_call("Camera startup scene=1 rejected_ir=1 last_ir_age_ms=500")
            record.assert_any_call("First fresh camera IR views=1")

    def test_camera_wait_honors_stop_and_reports_a_persistently_missing_provider(self):
        worker = self.worker
        parent = worker.Parent()
        with patch.object(worker.select, "select", return_value=([], [], [])):
            parent.last -= 30
            self.assertTrue(parent.poll(None))  # The app sends heartbeats only after ready.
            with self.assertRaisesRegex(TimeoutError, "heartbeat"):
                parent.poll(object())
            parent.stopped = True
            with worker.camera_feed("HEADSET", parent) as feed:
                self.assertIsNone(feed)
            with (
                tempfile.TemporaryDirectory() as directory,
                patch.object(self.raw, "address", return_value=directory + "/missing.sock"),
                patch("frame_camera_runtime.Path", return_value=Path(directory)),
                patch.object(parent, "poll", side_effect=[True, True, False]),
                patch.object(worker.time, "monotonic", return_value=0) as clock,
                patch.object(
                    worker.time, "sleep", side_effect=lambda _: setattr(clock, "return_value", 21)
                ),
                patch.object(worker, "emit") as emit,
                worker.camera_feed("HEADSET", parent) as feed,
            ):
                self.assertIsNone(feed)
            emit.assert_called_once()
            self.assertEqual(emit.call_args.args, ("waiting",))
            self.assertIn("Restart Frame", emit.call_args.kwargs["message"])

    def test_palm_helper_retries_only_when_a_seed_can_be_computed(self):
        worker = self.worker
        track = self.tracking()
        point = np.array([0, 0, 0.4])
        pose = SimpleNamespace(time=1.025, rotation=np.eye(3), led=point)
        track.palm.update = Mock(return_value=pose)
        model = Mock()
        model.__enter__ = Mock(return_value=model)
        model.__exit__ = Mock()
        self.addCleanup(track.close)
        images = dict.fromkeys(track.front, np.zeros((2, 3), dtype=np.uint8))
        with (
            patch.object(
                worker, "FramePalmModel", side_effect=[BlockingIOError(), model, model]
            ) as launch,
            patch.object(worker.time, "monotonic", return_value=1) as clock,
            patch.object(worker.frame_debug, "failure") as failure,
            patch.object(worker, "ThreadPoolExecutor", wraps=worker.ThreadPoolExecutor) as pool,
        ):
            track.exposure(32, 1, images, bool)
            launch.assert_not_called()
            pool.assert_not_called()
            track.fix = 1.01, point
            track.exposure(32, 1.01, images, bool)
            track.exposure(32, 1.02, images, bool)
            launch.assert_called_once()
            pool.assert_not_called()
            failure.assert_called_once()
            clock.return_value = 1.3
            track.exposure(32, 1.025, images, bool)
            track.pending.result(timeout=1)
            self.assertEqual([event["op"] for event in track.harvest(1.05)], ["seed"])
            model.__exit__.assert_called_once()
            self.assertIsNone(track.executor)
            track.exposure(32, 1.05, images, bool)
            self.assertEqual(launch.call_count, 2)
            track.reacquire()
            track.fix = 1.07, point
            track.exposure(32, 1.07, images, bool)
            self.assertEqual(launch.call_count, 3)
            self.assertEqual(pool.call_count, 2)

    def test_request_ready_rearms_dark_baseline(self):
        worker = self.worker
        parent = worker.Parent()
        parent.dark_since = 1
        track = SimpleNamespace(
            led=worker.LedTracker(dict.fromkeys(("a", "b", "c", "d"))),
            lit_requested=True,
            first_ir=1,
            enabled_at=None,
        )
        track.led.baselines["a"] = 5
        with (
            patch.object(worker.select, "select", side_effect=[([0], [], []), ([], [], [])]),
            patch.object(os, "read", return_value=b'{"op":"request_ready"}\n'),
            patch.object(worker, "emit") as emit,
        ):
            self.assertTrue(parent.poll(track))
        emit.assert_called_once_with("ready")
        self.assertIsNone(parent.dark_since)
        self.assertIsNone(track.first_ir)
        self.assertFalse(track.lit_requested)
        self.assertFalse(any(track.led.baselines.values()))

    def test_aligned_samples_store_priors_without_gravity(self):
        worker = self.worker
        track = self.tracking()
        track.accept_alignment()
        parent = worker.Parent()
        parent.inputs = [0]
        sample = {"op": "sample", "time": 1.0, "up": [0, 1, 0] * 2, "prior": [0, 0, 0.4]}
        with (
            patch.object(worker.select, "select", side_effect=[([0], [], []), ([], [], [])]),
            patch.object(os, "read", return_value=json.dumps(sample).encode() + b"\n"),
        ):
            self.assertTrue(parent.poll(track))
        self.assertFalse(track.gravity)
        np.testing.assert_array_equal(track.priors[0][1], sample["prior"])

    def test_live_peer_close_and_stall_request_a_new_session(self):
        fcntl.fcntl(self.fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK)
        for case in ("ir", "scene", "stale", "quiet", "closed"):
            if case in ("ir", "scene", "stale"):
                self.send(2, exposure="scene" if case == "scene" else "ir", timestamp=1)
            elif case == "closed":
                self.sender.close()
            now = 0
            track = self.tracking()
            track.exposure = Mock(return_value=[])
            parent = SimpleNamespace(poll=lambda track: track is not None, inputs=[], dark_since=0)

            def wait(inputs, *_):
                nonlocal now
                now += 6
                return ([self.receiver] if now == 6 and case != "quiet" else [], [], [])

            with self.subTest(case=case):
                emit, debug = self.run_worker(
                    track,
                    parent,
                    wait,
                    lambda: now,
                    stamp=2 if case == "stale" else 1,
                    recording=case == "ir",
                )
                self.assertEqual(
                    [args.args[0] for args in emit.call_args_list], ["ready", "disconnected"]
                )
                if case == "ir":
                    self.assertTrue(
                        any("ir_row_bytes=4 " in call.args[1] for call in debug.send.call_args_list)
                    )
                if case in ("ir", "scene", "stale"):
                    self.assertEqual(json.loads(self.sender.recv(64)), {"release": 2})

    def test_worker_harvests_without_ir_and_wakes_for_reacquire(self):
        tracker = self.tracking()
        tracker.pending = Future()
        tracker.pending.set_result(
            SimpleNamespace(time=0.99, rotation=np.eye(3), led=np.array([0, 0, 0.4]))
        )
        cache = self.raw.BufferCache()
        cache.scene_control = True
        polls = 0

        def poll(track):
            nonlocal polls
            polls += 1
            if polls == 2:
                self.assertFalse(track.needs_seed)
                track.reacquire()
            return polls < 3

        def wait(inputs, *_):
            self.assertEqual(inputs, [self.receiver, 0])
            return [0], [], []

        parent = SimpleNamespace(poll=poll, inputs=[0])
        emit, _ = self.run_worker(tracker, parent, wait, lambda: 1, cache=cache)
        self.assertEqual([call.kwargs.get("op") for call in emit.call_args_list], [None, "seed"])
        self.sender.settimeout(1)
        self.assertEqual(json.loads(self.sender.recv(64)), {"scene": 0})
        self.assertEqual(json.loads(self.sender.recv(64)), {"scene": 1})

    def test_cached_camera_buffer_reuse_eviction_and_disconnect(self):
        raw = self.raw
        cache = raw.BufferCache()
        self.addCleanup(cache.close)
        fcntl.fcntl(self.fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_SHRINK)
        fd = os.open(f"/proc/self/fd/{self.fd}", os.O_RDONLY)
        self.addCleanup(os.close, fd)
        mapped = []
        mmap = raw.mmap.mmap

        def map_buffer(*args, **kwargs):
            mapping = mmap(*args, **kwargs)
            mapped.append(mapping)
            return mapping

        def send(seq, buf_id, register=False, stride=4):
            header = {
                "seq": seq,
                "time": 1,
                "exposure": "ir",
                "storage": "udmabuf",
                "scene_control": 1,
                "views": [["left", stride, 0, buf_id, 0 if register else -1]],
            }
            rights = [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [fd]))]
            self.sender.sendmsg([json.dumps(header).encode()], rights if register else [])

        def consume(kind, t, images):
            self.assertFalse(images["left"].flags.writeable)
            np.testing.assert_array_equal(images["left"], [[1, 2, 3], [4, 5, 6]])

        with patch.object(raw, "BUFFER_CACHE_SIZE", 2), patch.object(raw.mmap, "mmap", map_buffer):
            for seq, buf_id, register in [
                (1, 10, True),
                (2, 20, True),
                (3, 10, False),
                (4, 30, True),
            ]:
                send(seq, buf_id, register)
                raw.frame(
                    self.receiver,
                    self.cameras,
                    seq - 1,
                    consume,
                    cache=cache,
                    want_scene=lambda: False,
                )
                self.assertEqual(json.loads(self.sender.recv(64)), {"release": seq, "scene": 0})
            self.assertEqual([m.closed for m in mapped], [False, True, False])
            send(5, 20)
            with self.assertRaisesRegex(ValueError, "Unknown camera buffer"):
                raw.frame(self.receiver, self.cameras, 4, consume, cache=cache)
            send(6, 10, stride=5)
            with self.assertRaisesRegex(ValueError, "changed layout"):
                raw.frame(self.receiver, self.cameras, 5, consume, cache=cache)
            cache.close()
            self.assertTrue(all(m.closed for m in mapped))
            send(7, 10)
            with self.assertRaisesRegex(ValueError, "Unknown camera buffer"):
                raw.frame(self.receiver, self.cameras, 6, consume, cache=raw.BufferCache())

    def test_read_only_shared_backing_with_offset(self):
        offset = os.sysconf("SC_PAGE_SIZE")
        os.pwrite(self.fd, bytes([7, 8, 9, 0, 1, 2, 3, 0]), offset)
        fcntl.fcntl(self.fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_SHRINK)
        fd = os.open(f"/proc/self/fd/{self.fd}", os.O_RDONLY)
        self.addCleanup(os.close, fd)
        header = {
            "seq": 1,
            "time": 1.0,
            "exposure": "ir",
            "storage": "udmabuf",
            "views": [["left", 4, offset]],
        }

        def send(descriptor):
            self.sender.sendmsg(
                [json.dumps(header).encode()],
                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [descriptor]))],
            )

        def consume(kind, t, images):
            self.assertFalse(images["left"].flags.writeable)
            np.testing.assert_array_equal(images["left"], [[7, 8, 9], [1, 2, 3]])

        send(fd)
        self.raw.frame(self.receiver, self.cameras, 0, consume)
        self.assertEqual(json.loads(self.sender.recv(100)), {"release": 1})
        send(self.fd)
        with self.assertRaisesRegex(ValueError, "read-only"):
            self.raw.frame(self.receiver, self.cameras, 0, consume)

    def test_illumination_handoff_does_not_update_dark_baseline(self):
        tracker = self.tracking()
        tracker.lit_requested = True
        image = {"left": np.full((2, 3), 255, dtype=np.uint8)}
        with patch.object(tracker.led, "update", return_value=None) as update:
            self.assertEqual(tracker.exposure(38, 1.0, image, lambda _: True), [])
            tracker.enabled_at = 1.1
            self.assertEqual(tracker.exposure(38, 1.05, image, lambda _: True), [])
            update.assert_not_called()
            tracker.exposure(38, 1.2, image, lambda _: True)
            self.assertTrue(update.call_args.args[2])

    def test_restored_alignment_streams_led_without_using_a_pending_palm(self):
        tracker = self.tracking()
        tracker.lit_requested = tracker.check_resume = True
        tracker.enabled_at = 1.0
        fix = (np.array([0, 0, -0.5]), ("left", "right"))
        tracker.priors.append((1.1, fix[0]))
        with patch.object(tracker.led, "update", return_value=fix) as update:
            self.assertEqual(
                [event["op"] for event in tracker.exposure(38, 1.1, {}, bool)], ["led"]
            )
            np.testing.assert_array_equal(update.call_args.args[3], fix[0])
            self.assertTrue(update.call_args.kwargs["resume"])
            tracker.pending = Future()
            tracker.pending.set_result(SimpleNamespace(time=1.1))
            tracker.accept_alignment()
            self.assertFalse(tracker.needs_seed)
            self.assertEqual(
                [event["op"] for event in tracker.exposure(38, 1.2, {}, bool)], ["led"]
            )
            tracker.reacquire()
            self.assertTrue(tracker.needs_seed)

    def test_calibration_requires_four_models(self):
        with self.assertRaises(KeyError):
            self.raw.parse_calibration(
                {
                    "version": 1,
                    "device": {"device_serial_number": "HEADSET"},
                    "rig": {"cameras": []},
                    "metadata": {"cameras": {}},
                },
                "HEADSET",
            )
