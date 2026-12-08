import itertools
import unittest
from unittest.mock import patch

try:
    import numpy as np
except ImportError:
    np = None


@unittest.skipIf(np is None, "Frame optical tests need NumPy")
class FrameLedTrackingTest(unittest.TestCase):
    def setUp(self):
        from tools.frame_led_tracking import TRACKING_CAMERAS, LedTracker, calibrated_cameras

        cameras = []
        snapshot = {"cameras": {}}
        for name, (x, y) in zip(TRACKING_CAMERAS, ((-40, 0), (40, 0), (-65, 35), (65, 35))):
            cameras.append(
                {
                    "sourceCamera": name,
                    "cameraModel": "kb",
                    "width": 240,
                    "height": 200,
                    "extrinsics": {
                        "__units": "mm",
                        "position": [x, y, 0],
                        "plus_x": [1, 0, 0],
                        "plus_z": [0, 0, 1],
                    },
                    "intrinsics": {
                        "fx": 190,
                        "fy": 190,
                        "cx": 120,
                        "cy": 100,
                        "k1": 0.05,
                        "k2": -0.004,
                        "k3": 0,
                        "k4": 0,
                    },
                }
            )
            snapshot["cameras"][name] = {"serialNumber": name}
        cameras[2]["parent"] = "Cam1"
        cameras[3]["parent"] = "Cam0"
        basis = {"position": [0, 0, 0], "plus_x": [1, 0, 0], "plus_z": [0, 0, 1]}
        self.cams, _ = calibrated_cameras(
            {"cameras": cameras}, snapshot, {"cv": {"cad_from_cal": basis}, "head": basis}
        )
        self.make = lambda: LedTracker(self.cams)
        self.p = np.array([0.025, 0.033, 0.48])
        self.pixels = {k: [c.project(self.p)] for k, c in self.cams.items()}

    def track(self, views, tracker=None):
        tracker = tracker or self.make()
        for i in range(5):
            tracker.update(1 + i * 0.03, {k: [] for k in self.cams}, False)
        fix = None
        for i in range(3):
            fix = tracker.update(2 + i * 0.03, views, True)
        return fix

    def test_all_pairs_and_all_four(self):
        for keys in [*itertools.combinations(self.cams, 2), tuple(self.cams)]:
            with self.subTest(keys=keys):
                p, support = self.track({k: self.pixels[k] for k in keys})
                np.testing.assert_allclose(p, self.p, atol=1e-6)
                self.assertEqual(set(keys), set(support))

    def test_only_distinct_multicamera_sets_use_the_general_solver(self):
        keys = tuple(self.cams)
        with patch.object(np.linalg, "solve", wraps=np.linalg.solve) as solve:
            self.assertIsNotNone(self.track({k: self.pixels[k] for k in keys[:2]}))
            solve.assert_not_called()
            self.assertIsNotNone(self.track(self.pixels))
            self.assertEqual(solve.call_count, 3)

    def test_one_outlier_and_loss(self):
        t = self.make()
        bad = dict(self.pixels, upper_right=[[5, 12]])
        p, views = self.track(bad, t)
        self.assertEqual(len(views), 3)
        np.testing.assert_allclose(p, self.p, atol=1e-6)
        self.assertIsNone(t.update(2.09, {"upper_left": self.pixels["upper_left"]}, True))
        self.assertIsNone(t.update(2.3, {}, True))
        self.assertIsNone(t.update(2.33, self.pixels, True))
        self.assertIsNone(t.update(2.36, self.pixels, True))
        self.assertIsNotNone(t.update(2.39, self.pixels, True))

    def test_dark_background(self):
        t = self.make()
        for i in range(5):
            t.update(i * 0.03, self.pixels, False)
        for i in range(5):
            self.assertIsNone(t.update(1 + i * 0.03, self.pixels, True))

    def test_centroids(self):
        from tools.frame_led_tracking import centroids

        im = np.zeros((220, 230), dtype=np.uint8)
        im[200, 215:217] = [180, 240]
        (center,) = centroids(im)
        np.testing.assert_allclose(center, [215 + 240 / 420, 200])
        padded = np.zeros((220, 256), dtype=np.uint8)
        padded[:, :230] = im
        np.testing.assert_array_equal(centroids(padded[:, :230]), [center])

    def test_roi_first_then_full_frame_fallback(self):
        from tools import frame_led_tracking as led

        images = {}
        for key, camera in self.cams.items():
            camera.shape = (720, 960)
            camera.center = np.array([480, 360])
            camera.focal = np.array([400, 400])
            images[key] = np.full(camera.shape, 24, dtype=np.uint8)
            x, y = np.rint(camera.project(self.p)).astype(int)
            images[key][y, x] = 220
        tracker = self.make()
        for i in range(5):
            tracker.update(1 + i * 0.03, dict.fromkeys(self.cams, []), False)
        scanned = []

        def find(image, *args, **kwargs):
            scanned.append(image.shape)
            return led_centroids(image, *args, **kwargs)

        led_centroids = led.centroids
        with patch.object(led, "centroids", side_effect=find):
            for i in range(3):
                fix = tracker.update(2 + i * 0.03, None, True, self.p, images)
            self.assertEqual(scanned, [(321, 321)] * 12)
            np.testing.assert_allclose(fix[0], self.p, atol=0.005)
            scanned.clear()
            displaced = self.p + [0.55, 0, 0]
            fix = tracker.update(2.09, None, True, displaced, images)
            self.assertEqual(scanned.count((720, 960)), 4)
            self.assertTrue(any(28 < width <= 321 for _, width in scanned))
            np.testing.assert_allclose(fix[0], self.p, atol=0.005)
            scanned.clear()
            fix = tracker.update(2.12, None, True, self.p + [2, 0, -0.42], images)
            self.assertEqual(scanned, [(720, 960)] * 4)
            np.testing.assert_allclose(fix[0], self.p, atol=0.005)

    def test_newton_matches_bisection(self):
        from tools.frame_led_tracking import directions

        camera = self.cams["slam_left"]
        radius = np.linspace(0, 2.2, 1200)
        pixels = np.column_stack([radius, np.zeros_like(radius)]) * camera.focal + camera.center
        for coefficients in ([0.05, -0.004, 0, 0], [0.22, 0.03, 0.01, 0.005], [-0.12, 0.004, 0, 0]):
            with self.subTest(coefficients=coefficients):
                camera.distortion = np.array(coefficients)
                a, b, c, d = coefficients
                lo, hi = np.zeros_like(radius), np.full_like(radius, np.pi / 2)
                for _ in range(24):
                    mid = (lo + hi) / 2
                    t = mid**2
                    below = mid * (1 + t * (a + t * (b + t * (c + t * d)))) < radius
                    lo = np.where(below, mid, lo)
                    hi = np.where(below, hi, mid)
                expected = (lo + hi) / 2
                rays = directions(camera, pixels)
                valid = expected < np.pi / 2 - 1e-6
                np.testing.assert_array_equal(np.isfinite(rays).all(axis=1), valid)
                angle = np.arctan2(np.linalg.norm(rays[valid, :2], axis=1), rays[valid, 2])
                self.assertLess(np.max(np.abs(angle - expected[valid])), 1e-7)

    def test_dim_led_after_camera_pair_changes(self):
        tracker = self.make()
        self.assertIsNotNone(self.track(self.pixels, tracker))
        # A head turn moves the projection farther than the previous rig-space fix expects.
        point = self.p + [0.15, -0.02, 0.0]
        prior = point + [0.005, 0.0, 0.0]
        keys = ("slam_right", "upper_left")
        images = {k: np.full(self.cams[k].shape, 25, dtype=np.uint8) for k in keys}
        for k, image in images.items():
            x, y = np.rint(self.cams[k].project(point)).astype(int)
            image[y, x] = 83
            image[20, 20] = 100
        # A dim point is usable with a pose prior. One view only constrains the bearing.
        first = keys[0]
        self.assertIsNone(tracker.update(2.09, {first: []}, True, prior, images))
        origin, ray = tracker.bearing
        np.testing.assert_allclose(origin, self.cams[first].origin)
        self.assertLess(np.linalg.norm(np.cross(point - origin, ray)), 0.003)
        fixed, support = tracker.update(2.12, dict.fromkeys(keys, []), True, prior, images)
        np.testing.assert_allclose(fixed, point, atol=0.007)
        self.assertEqual(set(support), set(keys))
        self.assertIsNone(tracker.bearing)
        self.assertIsNone(tracker.update(2.15, dict.fromkeys(keys, []), True))

    def test_resume_finds_a_dim_led_and_rejects_existing_dim_background(self):
        keys = ("slam_right", "upper_left")
        detections = dict.fromkeys(keys, [])

        def images(point, brightness):
            result = {k: np.full(self.cams[k].shape, 25, dtype=np.uint8) for k in keys}
            for key, image in result.items():
                x, y = np.rint(self.cams[key].project(point)).astype(int)
                image[y, x] = brightness
            return result

        before = self.p - [0.08, 0, 0]
        illuminated = images(self.p, 83)
        for background in (25, 83):
            with self.subTest(background=background):
                tracker = self.make()
                dark = images(before, background)
                for i in range(5):
                    tracker.update(i * 0.03, detections, False, before, dark, resume=True)
                fix = None
                for i in range(4):
                    fix = tracker.update(
                        1 + i * 0.03, detections, True, self.p, illuminated, resume=True
                    )
                if background == 25:
                    position, support = fix
                    np.testing.assert_allclose(position, self.p, atol=0.008)
                    self.assertEqual(set(support), set(keys))
                else:
                    self.assertIsNone(fix)
