"""Read GRAY8 exposures explicitly shared by a local camera provider.

The producer listens on $XDG_RUNTIME_DIR/controller-utils-camera.sock (Unix
SEQPACKET). The first JSON packet contains version=1, device, rig and metadata
(factory calibration and named camera serials). Subsequent packets contain seq,
exposure ("ir" or "scene"), time (CLOCK_MONOTONIC_RAW seconds), and views, an
array of [camera serial, row stride] in SCM_RIGHTS descriptor order. The Frame
hook sends storage="udmabuf" with [serial, stride, offset] views. It advertises
scene_control=1, and after the reader uses scene control, sends
[serial, stride, offset, buf_id, fd_index], with fd_index=-1 for registered
buffers. The hook synchronizes DMA access and keeps the group immutable until
it receives {"release": seq} or confirms the reader has exited.
"""

import array
import errno
import fcntl
import json
import math
import mmap
import os
import socket
import struct
from collections import OrderedDict
from contextlib import ExitStack
from pathlib import Path

import numpy as np
from frame_led_tracking import calibrated_cameras
from frame_palm_bootstrap import head_transform

# Linux dma-buf UAPI: _IOW('b', 0, struct dma_buf_sync).
DMA_BUF_IOCTL_SYNC = 0x40086200
BUFFER_CACHE_SIZE = 64


def send_control(sock, **fields):
    try:
        sock.sendall(json.dumps(fields).encode())
    except (ConnectionError, TimeoutError) as exc:
        raise EOFError("Raw camera feed disconnected") from exc


class BufferCache:
    def __init__(self):
        self.buffers = OrderedDict()
        self.scene_control = False
        self.want_scene = True

    def close(self):
        for _, _, mapping in self.buffers.values():
            mapping.close()
        self.buffers.clear()

    def set_scene(self, sock, want_scene):
        if self.scene_control and self.want_scene != want_scene:
            send_control(sock, scene=int(want_scene))
            self.want_scene = want_scene

    def view(self, stack, buf_id, fd, shape, stride, offset):
        if (
            type(buf_id) is not int
            or not 0 < buf_id <= 2**64 - 1
            or type(stride) is not int
            or type(offset) is not int
        ):
            raise ValueError("Invalid raw camera buffer registration")
        layout = shape, stride, offset
        if fd is None:
            entry = self.buffers.get(buf_id)
            if entry is None or entry[0] != layout:
                raise ValueError("Unknown camera buffer or changed layout")
            self.buffers.move_to_end(buf_id)
            return entry[1]
        if buf_id in self.buffers:
            raise ValueError("Repeated raw camera buffer registration")
        with ExitStack() as mapping:
            image = pixels(fd, shape, stride, mapping, offset=offset, udmabuf=True)
            self.buffers[buf_id] = (layout, image, mapping.pop_all())
        if len(self.buffers) > BUFFER_CACHE_SIZE:
            _, (_, _, mapping) = self.buffers.popitem(last=False)
            stack.callback(mapping.close)
        return image


def address():
    return (
        Path(os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}"))
        / "controller-utils-camera.sock"
    )


def receive(sock, stack):
    item = array.array("i")
    try:
        data, control, flags, _ = sock.recvmsg(
            131072, socket.CMSG_SPACE(4 * item.itemsize), socket.MSG_CMSG_CLOEXEC
        )
    except (ConnectionError, TimeoutError) as exc:
        raise EOFError("Raw camera feed disconnected") from exc
    fds = []
    for level, kind, payload in control:
        if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
            item.frombytes(payload)
    for fd in item:
        stack.callback(os.close, fd)
        fds.append(fd)
    if flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or len(fds) > 4:
        raise ValueError("Raw camera packet too large")
    if not data:
        raise EOFError("Raw camera feed disconnected")
    msg = json.loads(data)
    if not isinstance(msg, dict):
        raise ValueError("Invalid raw camera header")
    return msg, fds


def parse_calibration(packet, headset=None):
    serial = packet["device"]["device_serial_number"]
    if (
        packet.get("version") != 1
        or not isinstance(serial, str)
        or not serial
        or (headset is not None and serial != headset)
    ):
        raise ValueError("Raw camera feed does not match this Frame")
    cameras, config = calibrated_cameras(packet["rig"], packet["metadata"], packet["device"])
    if [camera.shape for camera in cameras.values()] != [(1024, 1056)] * 2 + [(480, 640)] * 2:
        raise ValueError("Invalid Frame camera dimensions")
    head_transform(config)
    return cameras, config


def calibration(sock, headset):
    with ExitStack() as stack:
        packet, fds = receive(sock, stack)
        if fds:
            raise ValueError("Unexpected camera descriptors in calibration")
        return parse_calibration(packet, headset)


def pixels(fd, shape, stride, stack, *, offset=0, udmabuf=False):
    height, width = shape
    if type(stride) is not int or not (0 < height <= 4096 and 0 < width <= stride <= 8192):
        raise ValueError("Invalid raw camera dimensions")
    size = stride * height
    if type(offset) is not int or offset < 0 or offset % mmap.PAGESIZE:
        raise ValueError("Invalid raw camera offset")
    if os.fstat(fd).st_size < offset + size:
        raise ValueError("Raw camera buffer is too short")
    if udmabuf:
        if fcntl.fcntl(fd, fcntl.F_GETFL) & os.O_ACCMODE != os.O_RDONLY or not (
            fcntl.fcntl(fd, fcntl.F_GET_SEALS) & fcntl.F_SEAL_SHRINK
        ):
            raise ValueError("Invalid read-only camera backing")
        buf = stack.enter_context(mmap.mmap(fd, size, access=mmap.ACCESS_READ, offset=offset))
        return np.ndarray(shape, np.uint8, buf, strides=(stride, 1))
    try:
        fcntl.ioctl(fd, DMA_BUF_IOCTL_SYNC, struct.pack("=Q", 1))  # START | READ
    except OSError as e:
        if e.errno != errno.ENOTTY:
            raise
        seals = fcntl.fcntl(fd, fcntl.F_GET_SEALS)
        if seals & (fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK) != (
            fcntl.F_SEAL_WRITE | fcntl.F_SEAL_SHRINK
        ):
            raise ValueError("Unsealed camera memory")
    else:
        stack.callback(fcntl.ioctl, fd, DMA_BUF_IOCTL_SYNC, struct.pack("=Q", 5))  # END | READ
    buf = stack.enter_context(mmap.mmap(fd, size, access=mmap.ACCESS_READ))
    return np.ndarray(shape, np.uint8, buf, strides=(stride, 1))


def frame(sock, cameras, previous, consume, *, cache=None, want_scene=None):
    with ExitStack() as stack:
        pkt, fds = receive(sock, stack)
        seq, t, views = pkt["seq"], pkt["time"], pkt["views"]
        storage = pkt.get("storage")
        kind = {"ir": 38, "scene": 32}[pkt["exposure"]]
        if (
            type(seq) is not int
            or seq <= previous
            or not math.isfinite(t)
            or t <= 0
            or not isinstance(views, list)
            or not 0 < len(views) <= 4
            or storage not in (None, "udmabuf")
        ):
            raise ValueError("Invalid raw camera group")
        images = {}
        used = set()
        for index, view in enumerate(views):
            if not isinstance(view, list):
                raise ValueError("Invalid raw camera view")
            buf_id, fd_index = None, index
            if storage == "udmabuf" and len(view) == 5:
                serial, stride, offset, buf_id, fd_index = view
                if cache is None or buf_id is None:
                    raise ValueError("Invalid raw camera buffer registration")
            elif storage == "udmabuf":
                serial, stride, offset = view
            else:
                serial, stride = view
                offset = 0
            if serial not in cameras or serial in images:
                raise ValueError("Unknown or repeated raw camera")
            if type(fd_index) is not int or not -1 <= fd_index < len(fds) or fd_index in used:
                raise ValueError("Invalid raw camera descriptor index")
            fd = None
            if fd_index >= 0:
                used.add(fd_index)
                fd = fds[fd_index]
            shape = cameras[serial].shape
            if buf_id is not None:
                images[serial] = cache.view(stack, buf_id, fd, shape, stride, offset)
            else:
                images[serial] = pixels(
                    fd, shape, stride, stack, offset=offset, udmabuf=storage == "udmabuf"
                )
        if len(used) != len(fds):
            raise ValueError("Unexpected raw camera descriptors")
        events = consume(kind, t, images)
        images.clear()
    fields = {"release": seq}
    if cache is not None:
        cache.scene_control |= pkt.get("scene_control") == 1
        if cache.scene_control and want_scene is not None:
            cache.want_scene = want_scene()
            fields["scene"] = int(cache.want_scene)
    send_control(sock, **fields)
    return seq, events
