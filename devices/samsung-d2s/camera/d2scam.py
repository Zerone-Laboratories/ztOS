#!/usr/bin/env python3
"""The Note 10+'s cameras as OpenCV pictures.

    import cv2, d2scam
    with d2scam.Camera("main", mode="fast") as cam:     # main, wide or front
        ok, frame = cam.read()                  # BGR, 8 bit, upright
        cv2.imwrite("photo.jpg", frame)

  mode      main              wide              front         pictures at most
  "video"   2016x1512, 30/s   2304x1728, 60/s   1824x1368, 30/s   (default)
  "fast"    2016x1134, 240/s  1152x864, 112/s   1984x1120, 240/s
  "4k"      4032x2268, 60/s
  "photo"   4032x3024, 30/s   4608x3456, 30/s   3648x2736, 30/s

  size  "small" (default): half of that in each direction, quick; "full": every
        pixel, slow
  fps   fewer pictures, each with more light: in a room, "fast" with fps=60
  auto  False: set exposure (lines) and gain (1.0 to 16.0) with cam.set()
  focus 0 to 511, main and front only; cam.autofocus() finds the sharpest

read() gives the newest picture: a slow program skips some instead of lagging.
cam.burst(200) keeps every frame, for slow motion: raw ones, up to what fits in
memory (4.5 MB each on "fast"); cam.picture(raw) makes a picture of one.

The sensors give raw 10-bit Bayer data and there is no driver for the phone's
picture processor, so exposure, white balance and colour are done here, simply.

From a shell: d2scam.py NAME FILE.jpg [photo]
"""
import ctypes
import glob
import os
import re
import subprocess
import sys

import cv2
import numpy as np

_CW, _CCW = cv2.ROTATE_90_CLOCKWISE, cv2.ROTATE_90_COUNTERCLOCKWISE
# sensor, turn that makes the picture upright, modes
CAMERAS = {
    "main": ("s5k2l4", _CW, {"video": (2016, 1512), "fast": (2016, 1134), "4k": (4032, 2268),
                             "photo": (4032, 3024)}),
    "wide": ("s5k3p9", _CW, {"video": (2304, 1728), "fast": (1152, 864), "photo": (4608, 3456)}),
    "front": ("s5k3j1", _CCW, {"video": (1824, 1368), "fast": (1984, 1120), "photo": (3648, 2736)}),
}
BLACK, WHITE = 64, 1023
COLOUR = 64             # how far colours are pushed from grey, of 128: the sensor's are pale
TARGET = 0.18           # mean brightness automatic exposure aims for, linear
EXPOSURE, GAIN, VBLANK, FOCUS = 0x00980911, 0x009e0903, 0x009e0901, 0x009a090a

_ptr, _int = ctypes.c_void_p, ctypes.c_int


def _library():
    here = os.path.dirname(os.path.abspath(__file__))
    for path in (os.path.join(here, "libd2scam.so"), "/usr/local/lib/d2s-camera/libd2scam.so"):
        if os.path.exists(path):
            lib = ctypes.CDLL(path, use_errno=True)
            break
    else:
        raise ImportError("libd2scam.so is missing (made from d2scam.c)")
    for name, result, args in (
            ("d2_open", _ptr, (ctypes.c_char_p, _int, _int)), ("d2_close", None, (_ptr,)),
            ("d2_next", _ptr, (_ptr, _int, _int)), ("d2_done", None, (_ptr,)),
            ("d2_seq", ctypes.c_uint32, (_ptr,)), ("d2_when", ctypes.c_double, (_ptr,)),
            ("d2_burst", _int, (_ptr, _ptr, _int, ctypes.c_size_t, _ptr)),
            ("d2_set", _int, (_int, ctypes.c_uint32, ctypes.c_int32)),
            ("d2_stats", None, (_ptr, _int, _int, _int, _ptr)),
            ("d2_picture", None, (_ptr, _int, _int, _ptr, _int, _int, _ptr, _int))):
        f = getattr(lib, name)
        f.restype, f.argtypes = result, args
    return lib


_lib = _library()


def _run(*cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode:
        raise RuntimeError(f"{' '.join(cmd)}: {(p.stderr or p.stdout).strip()}")
    return p.stdout


def _find(sensor):
    """the media device and the device node of each entity of one camera"""
    for media in sorted(glob.glob("/dev/media[0-9]*")):
        try:
            text = _run("media-ctl", "-d", media, "-p")
        except RuntimeError:
            continue
        if sensor not in text:
            continue
        nodes = {}
        for part in text.split("- entity ")[1:]:
            name = re.match(r"\d+: (.*?) \(", part)[1]
            node = re.search(r"device node name (\S+)", part)
            nodes[name] = node[1] if node else None
        return media, nodes
    raise RuntimeError(f"{sensor}: no such camera (are its drivers loaded? d2s-camera status)")


class Camera:
    def __init__(self, name="main", size="small", mode="video", auto=True, focus=None, fps=None):
        self._cam = self._lens = self._ctl = None
        sensor, self.turn, modes = CAMERAS[name]
        if mode not in modes:
            raise ValueError(f"{name} has the modes {', '.join(modes)}")
        self.width, self.height = modes[mode]
        self.size, self.auto = size, auto
        media, nodes = _find(sensor)
        entity = next(n for n in nodes if n.startswith(sensor))
        csis = next(n for n in nodes if n.startswith("csis-"))
        video = next(d for n, d in nodes.items() if "capture" in n)
        lens = next((d for n, d in nodes.items() if n.startswith("ak7374")), None)
        for e in (entity, csis):
            _run("media-ctl", "-d", media, "-V", f'"{e}":0 [fmt:SGRBG10_1X10/{self.width}x{self.height}]')
        # a longer pause between frames leaves room for a longer exposure
        value = self._controls(nodes[entity])
        lines = value("pixel_rate", "value") / (self.width + value("horizontal_blanking", "value"))
        vmin, vmax = value("vertical_blanking", "min"), value("vertical_blanking", "max")
        most = lines / (self.height + vmin)
        vblank = vmin if not fps or fps >= most else min(int(lines / fps - self.height), vmax)
        self.fps = lines / (self.height + vblank)
        try:
            self._ctl = os.open(nodes[entity], os.O_RDWR)
            self._control(self._ctl, VBLANK, vblank)
            value = self._controls(nodes[entity])
            self._emin, self._emax = value("exposure", "min"), value("exposure", "max")
            if lens:                # the lens has power while its node is open
                try:
                    self._lens = os.open(lens, os.O_RDWR)
                except OSError:
                    pass
            if focus is not None:
                self.focus(focus)
            self._total = self._emax * 4.0
            self._wb = np.array([1.8, 1.0, 1.8], np.float32)     # B, G, R
            self._digital = 1.0     # what exposure and gain could not give
            self._count = 0
            self._lut = None
            self._apply()
            self._cam = _lib.d2_open(video.encode(), self.width, self.height)
            if not self._cam:
                e = ctypes.get_errno()
                raise RuntimeError(f"{name}: {os.strerror(e)}" + (" (in use by another program?)" if e == 16 else ""))
        except BaseException:
            self.release()
            raise

    @staticmethod
    def _controls(node):
        text = _run("v4l2-ctl", "-d", node, "-l")
        return lambda name, what: int(re.search(rf"\b{name} .*?\b{what}=(\d+)", text)[1])

    @staticmethod
    def _control(fd, ident, value):
        if _lib.d2_set(fd, ident, int(value)):
            raise OSError(ctypes.get_errno(), f"control {ident:#x} = {value}")

    def _apply(self):
        exposure = int(np.clip(self._total, self._emin, self._emax))
        self.set(exposure, float(np.clip(self._total / exposure, 1.0, 16.0)))

    def set(self, exposure, gain):
        self.exposure, self.gain = int(exposure), float(gain)
        self._control(self._ctl, EXPOSURE, self.exposure)
        self._control(self._ctl, GAIN, self.gain * 32)

    def focus(self, position):
        if self._lens is None:
            raise RuntimeError("this camera's focus cannot be moved")
        self._control(self._lens, FOCUS, position)

    def autofocus(self):
        """try the whole range, then around the best, on the middle of the picture"""
        wait = max(4, int(self.fps / 12))           # the lens moves, then a whole new frame

        def sharpness(position):
            self.focus(position)
            for _ in range(wait):
                ok, raw = self.read_raw()
                if not ok:
                    raise RuntimeError("the camera gives no pictures")
            h, w = raw.shape
            green = raw[h // 4 & ~1:h * 3 // 4:2, w // 4 & ~1:w * 3 // 4:2].astype(np.float32)
            green = cv2.GaussianBlur(green, (0, 0), 2)
            return float(cv2.Laplacian(green, cv2.CV_32F).var() / max(green.mean() - BLACK, 1) ** 2)
        best = max(range(0, 512, 40), key=sharpness)
        best = max(range(max(best - 30, 0), min(best + 31, 512), 10), key=sharpness)
        self.focus(best)
        self.read_raw()
        return best

    def _next(self, timeout=5):
        p = _lib.d2_next(self._cam, 1, int(timeout * 1000))
        if p:
            self.sequence, self.time = _lib.d2_seq(self._cam), _lib.d2_when(self._cam)
        return p

    def _array(self, p):
        kind = ctypes.c_uint16 * (self.width * self.height)
        return np.frombuffer(kind.from_address(p), np.uint16).reshape(self.height, self.width)

    def read_raw(self, timeout=5):
        """the newest raw frame not seen yet: 10-bit GRBG in uint16, not turned"""
        p = self._next(timeout)
        if not p:
            return False, None
        raw = self._array(p).copy()
        _lib.d2_done(self._cam)
        return True, raw

    def _measure(self, p):
        s = np.empty(6, np.float32)
        _lib.d2_stats(p, self.width, self.height, BLACK, s.ctypes.data)
        level = float(2 * s[0] + s[1] + s[2]) / 4 / (WHITE - BLACK)
        if s[3] > 2:                                                    # grey world
            want = np.clip(np.array([s[3] / max(s[5], 1), 1, s[3] / max(s[4], 1)], np.float32), 0.5, 4)
            self._wb = want if self._count < 10 else self._wb * 0.9 + want * 0.1
        if self.auto:                               # a change shows 2 frames later
            step = float(np.clip(TARGET / max(level, 0.001), 0.25, 4))
            if not 0.85 < step < 1.18:
                self._total = float(np.clip(self._total * step ** 0.7, self._emin, self._emax * 16))
                self._apply()
            self._digital = min(max(step, 1.0), 4.0) if self.gain >= 15.9 else 1.0
        x = np.maximum(np.arange(1024, dtype=np.float32) - BLACK, 0) / (WHITE - BLACK)
        x = np.clip(x * self._wb[:, None] * self._digital, 0, 1) ** (1 / 2.2) * 255
        self._lut = np.ascontiguousarray(x.astype(np.uint8))

    def _develop(self, p):
        if self.size == "full":
            lut = self._lut
            bgr = cv2.cvtColor(self._array(p), cv2.COLOR_BayerGRBG2BGR)
            bgr = cv2.merge([np.take(t, c, mode="clip") for t, c in zip(lut, cv2.split(bgr))])
            k = COLOUR / 128
            grey = np.float32([[0.11, 0.59, 0.30]] * 3)
            return cv2.rotate(cv2.transform(bgr, (1 + k) * np.eye(3, dtype=np.float32) - k * grey), self.turn)
        out = np.empty((self.width // 2, self.height // 2, 3), np.uint8)
        _lib.d2_picture(p, self.width, self.height, self._lut.ctypes.data, COLOUR,
                        self.turn == _CW, out.ctypes.data, 4)
        return out

    def read(self):
        p = self._next()
        if not p:
            return False, None
        # exposure and colour some 20 times a second, at any speed
        if self._lut is None or self._count % max(3, int(self.fps / 20)) == 0:
            self._measure(p)
        self._count += 1
        picture = self._develop(p)
        _lib.d2_done(self._cam)
        return True, picture

    def burst(self, count):
        """count raw frames in a row, and how many of them were lost"""
        raw = np.empty((count, self.height, self.width), np.uint16)
        raw.fill(0)                 # have the memory before the first frame
        made = ctypes.c_int()
        got = _lib.d2_burst(self._cam, raw.ctypes.data, count, raw[0].nbytes, ctypes.addressof(made))
        return raw[:got], made.value - got

    def picture(self, raw):
        """a picture of a raw frame, with the exposure and colour of the last read()"""
        raw = np.ascontiguousarray(raw)
        if self._lut is None:
            self._measure(raw.ctypes.data)
        return self._develop(raw.ctypes.data)

    def settle(self, seconds=1.0):
        """let exposure and white balance find their place"""
        for _ in range(max(12, int(self.fps * seconds))):
            if not self.read()[0]:
                raise RuntimeError("the camera gives no pictures")

    def release(self):
        if self._cam:
            _lib.d2_close(self._cam)
        for fd in (self._ctl, self._lens):
            if fd is not None:
                os.close(fd)
        self._cam = self._ctl = self._lens = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.release()


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in CAMERAS:
        sys.exit(__doc__)
    photo = "photo" in sys.argv[3:]
    with Camera(sys.argv[1], size="full" if photo else "small", mode="photo" if photo else "video") as cam:
        cam.settle()
        if sys.argv[1] != "wide":
            print("focus", cam.autofocus())
            cam.settle(0.2)
        ok, picture = cam.read()
        if not ok or not cv2.imwrite(sys.argv[2], picture):
            sys.exit("no picture")
        print(f"{sys.argv[2]}: {picture.shape[1]}x{picture.shape[0]}, exposure {cam.exposure}, gain {cam.gain:.1f}")
