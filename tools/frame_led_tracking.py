"""Four-camera IR association in the factory calibration frame (metres)."""

from itertools import combinations

import numpy as np

try:
    from .frame_palm_bootstrap import Camera
except ImportError:
    from frame_palm_bootstrap import Camera

TRACKING_CAMERAS = ("slam_left", "slam_right", "upper_left", "upper_right")
ISOLATION = 65
NEIGHBORS = tuple((dy, dx) for dy in (-1, 0, 1) for dx in (-1, 0, 1) if dx or dy)


def calibrated_cameras(rig, metadata, device):
    """The factory exports all four extrinsics in Cam0, including parent-labelled cameras."""
    cameras = {}
    entries = {c["sourceCamera"]: c for c in rig["cameras"]}
    for name in TRACKING_CAMERAS:
        config = dict(entries[name])
        parent = config.pop("parent", None)
        if parent not in (None, {"upper_left": "Cam1", "upper_right": "Cam0"}.get(name)):
            raise ValueError("Unknown camera calibration layout")
        serial = metadata["cameras"][name]["serialNumber"]
        if not serial or serial in cameras:
            raise ValueError("Missing or repeated camera serial")
        cameras[serial] = Camera(config)
    cad = device["cv"]["cad_from_cal"]
    head = device["head"]

    def axes(entry):
        x, z = np.array(entry["plus_x"]), np.array(entry["plus_z"])
        return np.column_stack([x, np.cross(z, x), z])

    head_from_cal = np.column_stack(
        [axes(head).T @ axes(cad), axes(head).T @ (np.array(cad["position"]) - head["position"])]
    )
    return cameras, {"head_from_cal": head_from_cal, "cameras": entries}


def centroids(image, threshold=160, max_area=100):
    """Find small, isolated bright components in the short exposure."""
    if image.ndim != 2 or image.dtype != np.uint8:
        raise ValueError("Expected grayscale IR image")
    flat = np.flatnonzero(image >= threshold)
    if len(flat) > 4096:
        return []
    y, x = np.divmod(flat, image.shape[1])
    remaining = set(zip(y.tolist(), x.tolist()))
    centers = []
    while remaining:
        pending = [remaining.pop()]
        area = weight = x_sum = y_sum = 0
        while pending:
            row, col = pending.pop()
            area += 1
            if area <= max_area:
                w = int(image[row, col])
                weight += w
                x_sum += col * w
                y_sum += row * w
            for dy, dx in NEIGHBORS:
                neighbor = (row + dy, col + dx)
                if neighbor in remaining:
                    remaining.remove(neighbor)
                    pending.append(neighbor)
        if area <= max_area:
            centers.append(np.array([x_sum, y_sum]) / weight)
    return centers if len(centers) <= 128 else []


def dim_centroid(image, expected):
    """Look for a compact IR point against the local background near the IMU projection."""
    x, y = np.rint(expected).astype(int)
    h, w = image.shape
    if not (-6 <= x < w + 6 and -6 <= y < h + 6):
        return None
    left, top = max(0, x - 14), max(0, y - 14)
    crop = image[top : y + 15, left : x + 15]
    median, high = np.percentile(crop, [50, 90])
    threshold = max(55, high + 18, median + 3 * (high - median))
    if threshold >= 160:
        return None
    peaks = [p + [left, top] for p in centroids(crop, threshold, max_area=32)]
    close = [p for p in peaks if np.linalg.norm(p - expected) < 12]
    return close[0] if len(close) == 1 else None


def directions(camera, pixels):
    xy = (pixels - camera.center) / camera.focal
    radius = np.linalg.norm(xy, axis=1)
    limit = np.pi / 2
    a, b, c, d = camera.distortion
    t = limit * limit
    target = np.minimum(radius, limit * (1 + t * (a + t * (b + t * (c + t * d)))))
    angle = np.minimum(radius, limit)
    for _ in range(5):
        t = angle * angle
        error = angle * (1 + t * (a + t * (b + t * (c + t * d)))) - target
        slope = 1 + t * (3 * a + t * (5 * b + t * (7 * c + t * 9 * d)))
        step = error / np.maximum(slope, 1e-12)
        angle = np.clip(angle - step, 0, limit)
    fallback = ~(np.abs(step) <= 1e-9) | (np.abs(angle - (limit - 1e-6)) < 1e-7)
    if np.any(fallback):
        r = radius[fallback]
        lo, hi = np.zeros_like(r), np.full_like(r, limit)
        for _ in range(24):
            mid = (lo + hi) / 2
            t = mid * mid
            below = mid * (1 + t * (a + t * (b + t * (c + t * d)))) < r
            lo = np.where(below, mid, lo)
            hi = np.where(below, hi, mid)
        angle[fallback] = (lo + hi) / 2
    rays = np.column_stack(
        [xy * (np.sin(angle) / np.maximum(radius, 1e-15))[:, None], np.cos(angle)]
    )
    rays[angle >= limit - 1e-6] = np.nan
    return rays @ camera.axes


class LedTracker:
    def __init__(self, cameras):
        if len(cameras) != 4:
            raise ValueError("Expected four calibrated tracking cameras")
        self.cameras = cameras
        self.dark = {k: np.empty((0, 2)) for k in cameras}
        self.resume_dark = {k: np.empty((0, 2)) for k in cameras}
        self.baselines = dict.fromkeys(cameras, 0)
        self.last = None
        self.streak = 0
        self.time = -np.inf
        self.bearing = None

    def update(self, t, detections, illuminated, prior=None, images=None, *, resume=False):
        """One synchronized exposure group, with absent cameras omitted."""
        keys = images.keys() if detections is None else detections.keys()
        if not np.isfinite(t) or t <= self.time or not keys <= self.cameras.keys():
            raise ValueError("Invalid IR exposure time or camera")
        self.time = t
        self.bearing = None
        predicted = self.last is not None and t - self.last[0] < 0.15
        expected = {}
        if prior is not None and (illuminated or resume):
            for key in keys:
                camera = self.cameras[key]
                if (prior - camera.origin) @ camera.axes[2] > 0:
                    expected[key] = camera.project(prior)
        fix = None
        if detections is None and illuminated and expected:
            local, bounds = {}, {}
            for key, (x, y) in expected.items():
                image = images[key]
                h, w = image.shape
                if not (-80 <= x < w + 80 and -80 <= y < h + 80):
                    continue
                x, y = round(x), round(y)
                left, top = max(x - 160, 0), max(y - 160, 0)
                right, bottom = min(x + 161, w), min(y + 161, h)
                local[key] = [p + (left, top) for p in centroids(image[top:bottom, left:right])]
                bounds[key] = (
                    (left + ISOLATION if left else 0, top + ISOLATION if top else 0),
                    (
                        right - ISOLATION if right < w else w,
                        bottom - ISOLATION if bottom < h else h,
                    ),
                )
            fix, _ = self._associate(
                t, local, illuminated, prior, images, resume, predicted, expected, bounds
            )
        if fix is None:
            if detections is None:
                detections = {k: centroids(im) for k, im in images.items()}
            fix, self.bearing = self._associate(
                t, detections, illuminated, prior, images, resume, predicted, expected, {}
            )
        if not predicted or not illuminated:
            self.streak, self.last = 0, None
        if fix is None:
            if self.streak < 3:
                self.streak, self.last = 0, None
            return None
        self.last = t, fix[0]
        self.streak += 1
        return fix if self.streak >= 3 else None

    def _associate(
        self, t, detections, illuminated, prior, images, resume, predicted, projections, bounds
    ):
        rays, origins, bearings = {}, {}, []
        for key, points in detections.items():
            camera = self.cameras[key]
            pixels = np.asarray(points, dtype=float).reshape(-1, 2)
            if len(pixels) > 128 or not np.isfinite(pixels).all():
                raise ValueError("Invalid IR centroids")
            if illuminated and self.baselines[key] < 5:
                continue
            expected = projections.get(key)
            if expected is not None:
                if (
                    images is not None
                    and len(pixels) < 128
                    and not np.any(np.linalg.norm(pixels - expected, axis=1) < 12)
                    and (weak := dim_centroid(images[key], expected)) is not None
                ):
                    pixels = np.vstack([pixels, weak])
            if not illuminated:
                self.baselines[key] += 1
                if resume and expected is not None:
                    offsets = pixels - expected
                    offsets = offsets[np.linalg.norm(offsets, axis=1) < 12]
                    if len(offsets):
                        self.resume_dark[key] = np.vstack([self.resume_dark[key], offsets])[-128:]
                dark = self.dark[key]
                pixels = pixels[~np.any(np.linalg.norm(pixels[:, None] - dark, axis=2) < 8, axis=1)]
                if len(pixels):
                    near = np.linalg.norm(pixels[:, None] - pixels, axis=2) < 8
                    keep = np.ones(len(pixels), dtype=bool)
                    for i in range(len(pixels)):
                        if keep[i]:
                            keep[i + 1 :] &= ~near[i, i + 1 :]
                    if len(dark) + keep.sum() > 512:
                        raise ValueError("Too much movement during LED blink")
                    self.dark[key] = np.vstack([dark, pixels[keep]])
                continue
            if not len(pixels):
                continue
            # The clustered LEDs on the stock VR controllers are a frequent distractor.
            near = np.linalg.norm(pixels[:, None] - pixels, axis=2) < ISOLATION
            new = np.ones(len(pixels), dtype=bool)
            if len(self.dark[key]):
                new &= np.linalg.norm(pixels[:, None] - self.dark[key], axis=2).min(axis=1) > 12
            if resume and expected is not None and len(self.resume_dark[key]):
                new &= (
                    np.linalg.norm(
                        (pixels - expected)[:, None] - self.resume_dark[key], axis=2
                    ).min(axis=1)
                    > 4
                )
            isolated = (near.sum(axis=1) <= 2) & new
            guided = np.zeros(len(pixels), dtype=bool)
            if expected is not None:
                near_prior = np.linalg.norm(pixels - expected, axis=1) < 12
                guided = isolated & near_prior
                # Allow a stereo consensus to recover the LED in a cluttered camera.
                isolated |= (near_prior & new) if resume else near_prior
            if predicted:
                near_last = np.linalg.norm(pixels - camera.project(self.last[1]), axis=1) < 10
                isolated |= (near_last & new) if resume else near_last
            if key in bounds:
                low, high = bounds[key]
                isolated &= np.all((low <= pixels) & (pixels < high), axis=1)
            if isolated.sum() > 8:
                isolated[:] = False
            selected = isolated | guided
            if not selected.any():
                continue
            r = directions(camera, pixels[selected])
            finite = np.isfinite(r).all(axis=1)
            bearings.extend((camera.origin, ray) for ray in r[finite & guided[selected]])
            candidates = r[finite & isolated[selected]]
            if len(candidates):
                rays[key] = candidates
                origins[key] = camera.origin

        estimate = self.last[1] if predicted else None
        solutions = []
        solved = set()
        for a, b in combinations(rays, 2):
            baseline = origins[a] - origins[b]
            for ia, u in enumerate(rays[a]):
                for ib, v in enumerate(rays[b]):
                    uv = u @ v
                    denom = 1 - uv**2
                    if denom < 0.0025:
                        continue
                    du, dv = u @ baseline, v @ baseline
                    s, z = (uv * dv - du) / denom, (dv - uv * du) / denom
                    if not 0.07 < min(s, z) or max(s, z) > 1.5:
                        continue
                    pa, pb = origins[a] + s * u, origins[b] + z * v
                    if np.linalg.norm(pa - pb) > 0.005:
                        continue
                    point = (pa + pb) / 2
                    support = {}
                    for key, candidates in rays.items():
                        offset = point - origins[key]
                        along = candidates @ offset
                        errors = np.linalg.norm(offset - along[:, None] * candidates, axis=1)
                        i = np.argmin(errors)
                        if along[i] > 0 and errors[i] <= 0.005:
                            support[key] = i
                    if len(support) < 2:
                        continue
                    subset = tuple(support.items())
                    if subset in solved:
                        continue
                    solved.add(subset)
                    if len(support) == 2:
                        if support == {a: ia, b: ib}:
                            dot, fitted = uv, point
                        else:
                            (ka, i), (kb, j) = subset
                            ra, rb = rays[ka][i], rays[kb][j]
                            dot = ra @ rb
                            if abs(dot) > 1 - 2 / 1600:
                                continue
                            delta = origins[ka] - origins[kb]
                            da, db = ra @ delta, rb @ delta
                            sa = (dot * db - da) / (1 - dot**2)
                            sb = (db - dot * da) / (1 - dot**2)
                            fitted = (origins[ka] + sa * ra + origins[kb] + sb * rb) / 2
                        if abs(dot) > 1 - 2 / 1600:
                            continue
                    else:
                        matrices = [np.eye(3) - np.outer(rays[k][i], rays[k][i]) for k, i in subset]
                        A = np.sum(matrices, axis=0)
                        if np.linalg.cond(A) > 1600:
                            continue
                        fitted = np.linalg.solve(
                            A, sum(m @ origins[k] for m, k in zip(matrices, support))
                        )
                    if predicted:
                        limit = 0.025 + 3 * (t - self.last[0])
                        if np.linalg.norm(fitted - estimate) > limit and (
                            prior is None or np.linalg.norm(fitted - prior) > limit
                        ):
                            continue
                    if not any(
                        support.keys() == old.keys() and np.linalg.norm(fitted - p) < 0.002
                        for p, old in solutions
                    ):
                        solutions.append((fitted, support))
        if not solutions:
            return None, bearings[0] if len(bearings) == 1 else None
        if prior is not None and any(np.linalg.norm(p - prior) < 0.10 for p, _ in solutions):
            estimate = prior
        solutions.sort(
            key=lambda item: (
                -len(item[1]),
                np.linalg.norm(item[0] - estimate) if estimate is not None else 0,
            )
        )
        position, support = solutions[0]
        for p, other in solutions[1:]:
            if len(other) == len(support) and np.linalg.norm(p - position) > 0.012:
                if (
                    estimate is None
                    or np.linalg.norm(p - estimate) - np.linalg.norm(position - estimate) < 0.015
                ):
                    return None, None
        return (position, tuple(support)), None
