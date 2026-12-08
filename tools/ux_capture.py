"""Capture CPhoto's window while a --replay script drives it (UX audit tool).

No input is synthesised on the desktop: the replay file is CPhoto's own message player.
Frames are saved whenever the window image changes, so each replay yields a storyboard.

  python tools/ux_capture.py --rec obj/ux-audit/rec/smoke.rec --state smoke

Options: --env K=V (repeatable), --file PATH (document opened before the replay),
--timeout S (default 90), --interval S (default 0.15), --keep-all.
"""

import argparse
import ctypes
import ctypes.wintypes as wt
import hashlib
import io
import os
import subprocess
import sys
import time

from PIL import Image

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)

PW_RENDERFULLCONTENT = 0x00000002


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
        ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
        ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG),
        ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wt.DWORD * 3)]


def top_levels(pid):
    """Visible top-level windows of pid, main 'cphoto' window first."""
    out = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        wpid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value != pid or not user32.IsWindowVisible(hwnd):
            return True
        r = wt.RECT()
        user32.GetWindowRect(hwnd, ctypes.byref(r))
        if r.right - r.left < 8 or r.bottom - r.top < 8:
            return True
        buf = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, buf, 256)
        out.append((hwnd, buf.value))
        return True

    user32.EnumWindows(cb, 0)
    out.sort(key=lambda t: 0 if t[1].lower() == "cphoto" else 1)
    return out


def find_window(pid):
    """Top-level window owned by pid whose class is 'cphoto'."""
    for hwnd, cls in top_levels(pid):
        if cls.lower() == "cphoto":
            return hwnd
    return None


def client_box(hwnd):
    """(x, y, w, h) of the client area inside the captured window image."""
    wr, cr = wt.RECT(), wt.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(wr)):
        return None
    if not user32.GetClientRect(hwnd, ctypes.byref(cr)):
        return None
    pt = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    cx, cy = pt.x - wr.left, pt.y - wr.top
    return cx, cy, cr.right - cr.left, cr.bottom - cr.top


def grab_raw(hwnd):
    """PrintWindow one window into (PIL RGB image, screen rect)."""
    rect = wt.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(rect)):
        return None, None
    w, h = rect.right - rect.left, rect.bottom - rect.top
    if w <= 0 or h <= 0:
        return None, None
    hdc = user32.GetWindowDC(hwnd)
    if not hdc:
        return None
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    gdi32.SelectObject(mem, bmp)
    ok = user32.PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT)
    if not ok:
        user32.PrintWindow(hwnd, mem, 0)
    bi = BITMAPINFO()
    bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.bmiHeader.biWidth = w
    bi.bmiHeader.biHeight = -h          # top-down
    bi.bmiHeader.biPlanes = 1
    bi.bmiHeader.biBitCount = 32
    bi.bmiHeader.biCompression = 0      # BI_RGB
    buf = ctypes.create_string_buffer(w * h * 4)
    n = gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, hdc)
    if n != h:
        return None, None
    img = Image.frombuffer("RGBA", (w, h), buf.raw, "raw", "BGRA", 0, 1).convert("RGB")
    return img, (rect.left, rect.top, w, h)


def grab_stable(pid, hwnd, settle=0.015):
    """A grab only counts if two reads a moment apart agree. The app paints the whole window DC at
    ~50 fps, and reading that DC while a blit is in flight returns part of one frame and part of
    the next (a collapsed dock row from one frame beside an open header from the next). Returns
    (None, extra) for an unstable frame so the caller can skip it."""
    a, extra = grab(pid, hwnd)
    if a is None:
        return None, extra
    time.sleep(settle)
    b, _ = grab(pid, hwnd)
    if b is None or a.tobytes() != b.tobytes():
        return None, extra
    return b, extra


def grab(pid, hwnd):
    """Main window plus its menus/tooltips/popups, composited, cropped to the client area."""
    img, base = grab_raw(hwnd)
    if img is None:
        return None, []
    bx, by, bw, bh = base
    extra = []
    for w, cls in top_levels(pid):
        if w == hwnd:
            continue
        sub, r = grab_raw(w)
        if sub is None:
            continue
        x, y = r[0] - bx, r[1] - by
        img.paste(sub, (x, y))
        extra.append((cls, x, y, r[2], r[3]))
    box = client_box(hwnd)
    if box:
        cx, cy, cw, ch = box
        img = img.crop((cx, cy, min(cx + cw, bw), min(cy + ch, bh)))
    return img, extra


def flatness(img):
    """0 = uniform (likely a black/failed grab), higher = real content."""
    small = img.resize((64, 40))
    px = list(small.getdata())
    lo = min(min(p) for p in px)
    hi = max(max(p) for p in px)
    return hi - lo


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rec", required=True, help="replay file, or 'none' for a normal launch")
    ap.add_argument("--state", required=True)
    ap.add_argument("--exe", default="cphoto.exe")
    ap.add_argument("--file")
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--timeout", type=float, default=90.0)
    ap.add_argument("--interval", type=float, default=0.1)
    ap.add_argument("--keep-all", action="store_true")
    ap.add_argument("--gpu-present", action="store_true",
                    help="capture a D3D flip-model window (frames can mix layouts; see env above)")
    a = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = os.path.join(root, "obj", "ux-audit", "raw", a.state)
    os.makedirs(out, exist_ok=True)
    for f in os.listdir(out):
        os.remove(os.path.join(out, f))

    env = dict(os.environ)
    # PrintWindow cannot read a flip-model D3D swapchain: it returns DWM content from an older
    # frame, so a capture can mix two layouts (a collapsed dock row from one frame with an open
    # header from the next) even though the app painted one frame. Captures therefore present
    # through GDI (same framebuffer, same chrome) unless --gpu-present asks otherwise.
    if not a.gpu_present and "CPHOTO_NO_GPU_PRESENT" not in env:
        env["CPHOTO_NO_GPU_PRESENT"] = "1"
    for kv in a.env:
        k, _, v = kv.partition("=")
        env[k] = v

    cmd = [os.path.join(root, a.exe)]
    if a.file:
        cmd.append(a.file)
    if a.rec != "none":
        cmd += ["--replay", os.path.join(root, a.rec)]
    proc = subprocess.Popen(cmd, cwd=root, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    hwnd = None
    t0 = time.time()
    while time.time() - t0 < 10 and hwnd is None:
        hwnd = find_window(proc.pid)
        if hwnd is None:
            if proc.poll() is not None:
                print("process exited before a window appeared:", proc.stdout.read().decode(errors="replace")[:2000])
                return 2
            time.sleep(0.05)
    if hwnd is None:
        print("no cphoto window found")
        proc.kill()
        return 2

    saved, last_hash, last_flat, seen_extra = 0, None, None, False
    t0 = time.time()
    while time.time() - t0 < a.timeout:
        if proc.poll() is not None:
            break
        img, extra = grab_stable(proc.pid, hwnd)
        if extra and not seen_extra:
            print("popups:", extra)
            seen_extra = True
        if img is None:
            time.sleep(a.interval)
            continue
        h = hashlib.blake2b(img.tobytes(), digest_size=12).hexdigest()
        if a.keep_all or h != last_hash:
            # skip frames that are uniform (black) unless it is the first one
            img.save(os.path.join(out, "f%03d.png" % saved))
            saved += 1
            last_hash = h
            last_flat = flatness(img)
        time.sleep(a.interval)

    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
    log = proc.stdout.read().decode(errors="replace") if proc.stdout else ""

    files = sorted(os.listdir(out))
    box = client_box(hwnd)
    print("state=%s pid=%s frames=%d last_flatness=%s client=%s" % (a.state, proc.pid, saved, last_flat, box))
    if files:
        print("first:", os.path.join(out, files[0]), "last:", os.path.join(out, files[-1]))
    if log.strip():
        print("--- app output ---")
        print(log[:3000])
    return 0


if __name__ == "__main__":
    sys.exit(main())
