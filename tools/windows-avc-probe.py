"""Measure a scrolling Windows desktop using decoded source IDs and DRM flip events."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import datetime
import json
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import time

import numpy as np

arg = argparse.ArgumentParser()
arg.add_argument("--serial", required=True)
arg.add_argument("--codec", choices=("avc", "hevc"), default="avc")
arg.add_argument("--seconds", type=int, default=70)
arg.add_argument("--base", type=int, required=True)
arg.add_argument("--out", type=Path, required=True)
arg.add_argument("--sdl", default=r"C:\Program Files\Moonlight Game Streaming\SDL2.dll")
arg.add_argument("--clock-port", type=int,
                 help="Local adb-forwarded port for usb-profile-clock on the board")
arg.add_argument("--clone", action="store_true",
                 help="Measure an existing clone with a centred marker and calibrated receiver marker ROI")
args = arg.parse_args()
if args.clone and args.codec != "hevc":
    arg.error("--clone currently uses the HEVC receiver's calibrated marker")
assert 0 <= args.base < 65535 - 61 * args.seconds and args.seconds >= 10
window_title = f"USB video presentation timing ({os.getpid()})"

def board(command):
    return subprocess.check_output(["adb", "-s", args.serial, "shell", command],
                                   timeout=15).decode(errors="replace").replace("\r", "")

def clock_samples(port):
    samples = []
    with socket.create_connection(("127.0.0.1", port), timeout=4) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for _ in range(140):
            begin = time.perf_counter_ns()
            sock.sendall(b"t")
            reply = bytearray()
            while len(reply) < 8:
                part = sock.recv(8 - len(reply))
                if not part:
                    raise RuntimeError("Board clock sampler disconnected")
                reply.extend(part)
            end = time.perf_counter_ns()
            samples.append([begin, struct.unpack("<Q", reply)[0], end])
    return samples

def topology():
    n, m = w.DWORD(), w.DWORD()
    assert c.windll.user32.GetDisplayConfigBufferSizes(2, c.byref(n), c.byref(m)) == 0
    p, q = c.create_string_buffer(n.value * 72), c.create_string_buffer(m.value * 64)
    assert c.windll.user32.QueryDisplayConfig(2, c.byref(n), p, c.byref(m), q, None) == 0
    return n.value, p, m.value, q

def paths(snap):
    return sorted(tuple(struct.unpack_from("<III", snap[1].raw, i*72+k)
                        for k in (0, 20)) for i in range(snap[0]))

def place_clone_window(rect):
    user = c.windll.user32
    user.FindWindowW.argtypes = [w.LPCWSTR, w.LPCWSTR]
    user.FindWindowW.restype = w.HWND
    hwnd = user.FindWindowW(None, window_title)
    user.SetWindowPos.argtypes = [w.HWND, w.HWND, I, I, I, I, w.UINT]
    if not hwnd:
        raise RuntimeError("Could not find the clone test window")
    user.WindowFromPoint.argtypes = [w.POINT]
    user.WindowFromPoint.restype = w.HWND
    user.GetAncestor.argtypes = [w.HWND, w.UINT]
    user.GetAncestor.restype = w.HWND
    points = [(0.4, 0.5), (0.5, 0.5), (0.6, 0.5), (0.15, 0.25), (0.85, 0.75)]
    visible = 0
    for x, y in points:
        owner = user.WindowFromPoint(w.POINT(rect.x+round(rect.w*x), rect.y+round(rect.h*y)))
        visible += bool(owner and user.GetAncestor(owner, 2) == hwnd)
    if visible < len(points):
        if not user.SetWindowPos(hwnd, w.HWND(-1), rect.x, rect.y, rect.w, rect.h, 0x0050):
            raise RuntimeError("Could not place the clone test window")
        user.SetForegroundWindow.argtypes = [w.HWND]
        user.SetForegroundWindow(hwnd)
    return visible

c.windll.user32.SetProcessDpiAwarenessContext(c.c_void_p(-4))
snap = topology()
sdl = c.CDLL(args.sdl)
I, P = c.c_int, c.c_void_p

class Rect(c.Structure):
    _fields_ = [(key, I) for key in ("x","y","w","h")]

def api(name, ret, *params):
    f = getattr(sdl, "SDL_" + name)
    f.restype, f.argtypes = ret, list(params)
    return f

R = c.POINTER(Rect)
changed = initialized = False
cursor_restore = None
cursor_visibility = None
trace = "/tmp/tspi-hevc-present.csv" if args.codec == "hevc" else "/tmp/tspi-h264-present.csv"
assert board("test -f " + trace + " && echo ready").strip() == "ready"
before = board("wc -c < " + trace).strip()
assert before.isdigit()
times = []
configuration = board("cat /sys/kernel/config/usb_gadget/rockchip/strings/0x409/product").strip()
codec_token = "Hevc" if args.codec == "hevc" else "Avc"
setting = re.search(rf"_{codec_token}([0-9]+)(?:_|$)", configuration)
if not setting or not 0 <= int(setting[1]) <= 51:
    raise ValueError(f"Expected {args.codec} with a valid advertised QP, got {configuration!r}")
size = re.search(r"_R([0-9]+)x([0-9]+)(?:_|$)", configuration)
if not size:
    raise ValueError(f"Missing desktop dimensions in {configuration!r}")
native_width, native_height = map(int, size.groups())
if args.clone:
    roi = board("cat /tmp/tspi-hevc-marker-roi").split()
    if len(roi) != 3 or not all(s.isdecimal() for s in roi):
        raise ValueError("Set the decoded marker region before starting the HEVC trace")
    marker_x, marker_y, marker_span = map(int, roi)
    if marker_y >= native_height or marker_span < 32 or marker_x+marker_span > native_width:
        raise ValueError(f"Marker region outside {native_width}x{native_height}")
result = {"local_start": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
          "source_seed": 20261209, "scroll_px_s": 185, "base": args.base,
          "width": native_width, "height": native_height, "codec": args.codec, "qp": int(setting[1]),
          "configuration": configuration, "paths_before": paths(snap)}
if args.clock_port:
    counter_hz = c.c_longlong()
    assert c.windll.kernel32.QueryPerformanceFrequency(c.byref(counter_hz))
    result["host_qpc_hz"] = counter_hz.value
    result["clock_before"] = clock_samples(args.clock_port)
try:
    assert snap[0] == 2 and c.windll.user32.SetDisplayConfig(*snap, 0x60) == 0
    cloned = len({p[0] for p in paths(snap)}) == 1
    if args.clone and not cloned:
        raise ValueError("Clone measurement requires an active cloned desktop")
    if cloned and not args.clone:
        assert c.windll.user32.SetDisplayConfig(0, None, 0, None, 0x84) == 0
        changed = True
        time.sleep(3)
    assert api("Init", I, c.c_uint)(32) == 0
    initialized = True
    screens = []
    bounds = api("GetDisplayBounds", I, I, R)
    for i in range(api("GetNumVideoDisplays", I)()):
        r = Rect()
        bounds(i, c.byref(r))
        if args.clone:
            if r.x == 0 and r.y == 0: screens.append((i,r))
        elif (r.x or r.y) and (r.w,r.h) == (native_width,native_height):
            screens.append((i,r))
    assert len(screens) == 1, "Could not identify the test desktop"
    i,r = screens[0]
    W,H = r.w,r.h
    if args.clone:
        # A pointer parked on a taskbar hot corner can repeatedly open a shell
        # flyout above the test. Restore it only if the user left it parked.
        cursor = w.POINT()
        if c.windll.user32.GetCursorPos(c.byref(cursor)):
            if min(cursor.x-r.x, r.x+W-1-cursor.x, cursor.y-r.y, r.y+H-1-cursor.y) < 50:
                parked = (r.x+W*9//10,r.y+H//8)
                if c.windll.user32.SetCursorPos(*parked):
                    cursor_restore = ((cursor.x,cursor.y),parked)
    result["source_size"] = [W,H]
    result["display_mode"] = "clone" if args.clone else "extended"
    window = api("CreateWindow",P,c.c_char_p,I,I,I,I,c.c_uint)(
        window_title.encode("ascii"),r.x,r.y,W,H,0x18014)
    assert window and api("GetWindowDisplayIndex",I,P)(window) == i
    rend = api("CreateRenderer",P,P,I,c.c_uint)(window,-1,2)
    assert rend
    tex = api("CreateTexture",P,P,c.c_uint,I,I,I)(rend,0x16362004,0,W,H)
    rng = np.random.default_rng(20261209)
    pixels = rng.integers(0,256,(H,W,4),dtype=np.uint8)
    pixels[:,:,3] = 255
    assert api("UpdateTexture",I,P,R,P,I)(tex,None,pixels.ctypes.data,W*4) == 0
    copy = api("RenderCopy",I,P,P,R,R)
    present, pump = api("RenderPresent",None,P), api("PumpEvents",None)
    color = api("SetRenderDrawColor",I,P,c.c_uint8,c.c_uint8,c.c_uint8,c.c_uint8)
    fill = api("RenderFillRect",I,P,R)
    bits = [Rect(16+8*b,16,8,8) for b in range(32)]
    box = Rect(16,16,256,8)
    if args.clone:
        xs = [round((48+b)*W/128) for b in range(33)]
        bits = [Rect(xs[b],H//2-8,xs[b+1]-xs[b],16) for b in range(32)]
        box = Rect(xs[0],H//2-8,xs[-1]-xs[0],16)
        result["test_window_visibility"] = []
        place_clone_window(r)
        cursor_visibility = api("ShowCursor",I,I)(-1)
        api("ShowCursor",I,I)(0)
    keyboard = api("GetKeyboardState",c.POINTER(c.c_uint8),c.POINTER(I))
    print("Running high-detail pattern on",result["display_mode"],"output",i,flush=True)
    start = time.perf_counter()
    result["source_clock_origin_s"] = start
    while time.perf_counter()-start < args.seconds:
        dt = time.perf_counter()-start
        if args.clone and len(times) % 30 == 0:
            result["test_window_visibility"].append([dt, place_clone_window(r)])
        y = int(dt*185) % H
        a,b = Rect(0,y,W,H-y), Rect(0,0,W,H-y)
        assert copy(rend,tex,c.byref(a),c.byref(b)) == 0
        if y:
            a,b = Rect(0,0,W,y), Rect(0,H-y,W,y)
            assert copy(rend,tex,c.byref(a),c.byref(b)) == 0
        marker = (0xb64d << 16) | (args.base + len(times))
        color(rend,0,0,0,255); fill(rend,c.byref(box))
        color(rend,255,255,255,255)
        for b in range(32):
            if marker & (1 << b): fill(rend,c.byref(bits[b]))
        present(rend)
        times.append(time.perf_counter()-start)
        pump()
        if args.clone and keyboard(None)[41]:
            raise InterruptedError("Clone benchmark stopped with Escape")
        delay = start + len(times)/60 - time.perf_counter()
        if delay > 0: time.sleep(delay)
    result["seconds"] = time.perf_counter()-start
finally:
    if cursor_visibility in (0,1): api("ShowCursor",I,I)(cursor_visibility)
    if initialized: api("Quit",None)()
    if cursor_restore:
        cursor = w.POINT()
        if c.windll.user32.GetCursorPos(c.byref(cursor)) and (cursor.x,cursor.y) == cursor_restore[1]:
            c.windll.user32.SetCursorPos(*cursor_restore[0])
    if changed:
        rc = c.windll.user32.SetDisplayConfig(*snap,0xa0)
        if rc: raise RuntimeError("Restoring display topology failed: " + str(rc))
    time.sleep(1)
    result["topology_restored"] = paths(topology()) == paths(snap)
    result["source_times_s"] = times
    if args.clock_port:
        result["clock_after"] = clock_samples(args.clock_port)
    text = board("tail -c +" + str(int(before)+1) + " " + trace)
    # The daemon flushes in blocks. Either boundary can cut through a CSV row.
    lines = text.split("\n")[1:-1]
    result["flips"] = []
    result["received"] = []
    result["timings"] = []
    result["decoded"] = []
    for line in lines:
        fields = line.split(",")
        if fields[0] in ("T","D") and len(fields) in ((12,) if fields[0] == "T" else (6,7)) and all(v.isdigit() for v in fields[1:]):
            result["timings" if fields[0] == "T" else "decoded"].append(list(map(int, fields[1:])))
            continue
        if len(fields) != 5:
            continue
        if fields[0] == "RX" and all(v.isdigit() for v in fields[1:]):
            result["received"].append(list(map(int, fields[1:])))
        elif all(v.lstrip("-").isdigit() for v in fields):
            result["flips"].append(list(map(int, fields)))
    result["panel_mode"] = board("head -10 /sys/kernel/debug/dri/0/summary")
    result["daemon_tail"] = board("tail -25 /tmp/tspi-usbmon.log")
    args.out.write_text(json.dumps(result,separators=(",",":")),encoding="utf-8")
    valid = [r for r in result["flips"] if args.base <= r[4] < args.base+len(times)]
    print("source",len(times),"flips",len(result["flips"]),"marked",len(valid),
          "restored",result["topology_restored"],flush=True)
