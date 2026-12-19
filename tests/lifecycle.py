"""Run ioswine's unmodified window and input fixtures on an isolated Win32 desktop."""
import _winapi
import argparse
import ctypes as ct
from ctypes import wintypes as wt
from contextlib import contextmanager
import msvcrt
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import unittest
import uuid

from PIL import Image

from ipa import BUILD, HOST, launcher


# subprocess.STARTUPINFO omits lpDesktop. Select it at child creation, never
# switch the interactive desktop or send input through the system input queue.
class Startup(ct.Structure):
    _fields_ = [("cb", wt.DWORD), ("reserved", wt.LPWSTR), ("desktop", wt.LPWSTR),
                ("title", wt.LPWSTR), ("geometry", wt.DWORD * 7), ("flags", wt.DWORD),
                ("show", wt.WORD), ("size", wt.WORD), ("reserved2", wt.LPVOID),
                ("stdin", wt.HANDLE), ("stdout", wt.HANDLE), ("stderr", wt.HANDLE)]


class Process(ct.Structure):
    _fields_ = [("handle", wt.HANDLE), ("thread", wt.HANDLE), ("pid", wt.DWORD), ("tid", wt.DWORD)]


user = ct.WinDLL("user32", use_last_error=True)
create = ct.WinDLL("kernel32", use_last_error=True).CreateProcessW
create.argtypes = [wt.LPCWSTR, wt.LPWSTR, wt.LPVOID, wt.LPVOID, wt.BOOL, wt.DWORD,
                   wt.LPVOID, wt.LPCWSTR, ct.POINTER(Startup), ct.POINTER(Process)]
enum_proc = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user.CreateDesktopW.argtypes = [wt.LPCWSTR, wt.LPCWSTR, wt.LPVOID, wt.DWORD, wt.DWORD, wt.LPVOID]
user.CreateDesktopW.restype = wt.HDESK
user.CloseDesktop.argtypes = [wt.HDESK]
user.EnumDesktopWindows.argtypes = [wt.HDESK, enum_proc, wt.LPARAM]
user.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
user.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ct.c_int]
user.GetClientRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
user.ClientToScreen.argtypes = [wt.HWND, ct.POINTER(wt.POINT)]
user.GetWindowRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
user.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT]
user.IsIconic.argtypes = [wt.HWND]
user.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user.InvalidateRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT), wt.BOOL]
user.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user.SetThreadDpiAwarenessContext.argtypes = [wt.HANDLE]
user.SetThreadDpiAwarenessContext.restype = wt.HANDLE
gdi = ct.WinDLL("gdi32", use_last_error=True)
gdi.CreateCompatibleDC.argtypes = [wt.HDC]
gdi.CreateCompatibleDC.restype = wt.HDC
gdi.CreateDIBSection.argtypes = [wt.HDC, wt.LPVOID, wt.UINT, ct.POINTER(wt.LPVOID), wt.HANDLE, wt.DWORD]
gdi.CreateDIBSection.restype = wt.HBITMAP
gdi.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi.SelectObject.restype = wt.HGDIOBJ
gdi.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi.DeleteDC.argtypes = [wt.HDC]


def spawn(command, desktop_name, output, errors):
    info = Startup(cb=ct.sizeof(Startup), desktop=desktop_name, flags=subprocess.STARTF_USESTDHANDLES)
    process = Process()
    with open(os.devnull, "rb") as inp, output.open("wb") as out, errors.open("wb") as err:
        info.stdin, info.stdout, info.stderr = [msvcrt.get_osfhandle(f.fileno()) for f in (inp, out, err)]
        for handle in (info.stdin, info.stdout, info.stderr):
            os.set_handle_inheritable(handle, True)
        line = ct.create_unicode_buffer(subprocess.list2cmdline(command))
        if not create(str(command[0]), line, None, None, True, subprocess.CREATE_NO_WINDOW,
                      None, None, ct.byref(info), ct.byref(process)):
            raise ct.WinError(ct.get_last_error())
    _winapi.CloseHandle(process.thread)
    return process


class Window:
    def __init__(self, process, desktop, output, trace, desktop_name):
        self.desktop_name = desktop_name
        self.process, self.output, self.trace = process, output, trace
        self.buffer = b""
        self.hwnd = None

        @enum_proc
        def visit(hwnd, unused):
            if self.owns(hwnd):
                self.hwnd = hwnd
            return True

        def locate():
            user.EnumDesktopWindows(desktop, visit, 0)
            return self.hwnd
        self.wait(locate, "window creation")

    def owns(self, hwnd):
        pid = wt.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(pid))
        if pid.value != self.process.pid:
            return False
        name = ct.create_unicode_buffer(64)
        user.GetClassNameW(hwnd, name, len(name))
        return name.value == "iUWP.Desktop"

    def wait(self, ready, stage, timeout=180, poll_ms=50):
        end = time.monotonic() + timeout
        while not ready():
            if _winapi.WaitForSingleObject(self.process.handle, poll_ms) == 0:
                raise AssertionError(f"guest exited during {stage}")
            if time.monotonic() >= end:
                raise TimeoutError(stage)

    def marker(self, name, observe=None):
        # Guest stdout can be buffered until exit. Consume each bridge trace
        # once, including a marker that spans two reads.
        token = b"iUWPUIKit " + name

        def seen():
            if observe:
                observe()
            chunk = self.buffer + self.trace.read()
            _, found, rest = chunk.partition(token)
            self.buffer = rest if found else chunk[-len(token):]
            return found
        self.wait(seen, name.decode())

    def post(self, message, wparam=0, lparam=0):
        if not self.owns(self.hwnd):
            raise AssertionError("lost the test window")
        if not user.PostMessageW(self.hwnd, message, wparam, lparam):
            raise ct.WinError(ct.get_last_error())

    def client_size(self):
        rect = wt.RECT()
        if not self.owns(self.hwnd) or not user.GetClientRect(self.hwnd, ct.byref(rect)):
            raise AssertionError("lost the test window")
        if not rect.right or not rect.bottom:
            raise AssertionError("missing client area")
        return rect.right, rect.bottom

    def client_image(self):
        """Ask only the test window to paint its entire client area, including letterboxing."""
        width, height = self.client_size()
        # A top-down, 32-bit BI_RGB DIB needs no palette or row padding.
        header = struct.pack("<IiiHH6I", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
        pixels = wt.LPVOID()
        dc = gdi.CreateCompatibleDC(None)
        if not dc:
            raise ct.WinError(ct.get_last_error())
        bitmap = old = None
        try:
            bitmap = gdi.CreateDIBSection(dc, header, 0, ct.byref(pixels), None, 0)
            if not bitmap or not pixels:
                raise ct.WinError(ct.get_last_error())
            old = gdi.SelectObject(dc, bitmap)
            # PW_RENDERFULLCONTENT avoids an all-black result on an inactive desktop.
            flags = 1 | 2  # PW_CLIENTONLY | PW_RENDERFULLCONTENT
            if not old or not self.owns(self.hwnd) or not user.PrintWindow(self.hwnd, dc, flags):
                raise AssertionError("cannot print the test window")
            gdi.GdiFlush()
            raw = ct.string_at(pixels, width * height * 4)
            return Image.frombytes("RGB", (width, height), raw, "raw", "BGRX")
        finally:
            if old:
                gdi.SelectObject(dc, old)
            if bitmap:
                gdi.DeleteObject(bitmap)
            gdi.DeleteDC(dc)

    def point(self, x, y):
        width, height = self.client_size()
        return (int(y * height) << 16) | int(x * width)

    def click(self, x=0.5, y=0.5):
        point = self.point(x, y)
        self.post(0x201, 1, point)  # WM_LBUTTONDOWN, MK_LBUTTON
        self.post(0x202, 0, point)  # WM_LBUTTONUP

    def wheel(self, delta, x=.5, y=.5):
        w, h = self.client_size()
        point = wt.POINT(int(x*w), int(y*h))
        if not user.ClientToScreen(self.hwnd, ct.byref(point)):
            raise ct.WinError(ct.get_last_error())
        self.post(0x20a, (delta & 65535) << 16, ((point.y & 65535) << 16) | (point.x & 65535))

    def drag(self, start, end, *, duration=.35, before_up=None):
        self.post(0x201, 1, self.point(*start))
        for i in range(1, 11):
            time.sleep(duration / 10)
            if i == 10 and before_up:
                before_up()
            pt = self.point(*(a + (b - a) * i / 10 for a, b in zip(start, end)))
            self.post(0x200 if i < 10 else 0x202, int(i < 10), pt)

    def relaunch(self, command, expected=0, *, library=False):
        errors = self.output.with_name("again.err")
        child = spawn(command, self.desktop_name, self.output.with_name("again.out"), errors)
        try:
            if _winapi.WaitForSingleObject(child.handle, 5000):
                _winapi.TerminateProcess(child.handle, 1)
                _winapi.WaitForSingleObject(child.handle, 10000)
                raise TimeoutError("second launch")
            if _winapi.GetExitCodeProcess(child.handle) != expected:
                raise AssertionError(errors.read_bytes()[-1000:])
        finally:
            _winapi.CloseHandle(child.handle)
        if not expected:
            self.wait(lambda: not user.IsIconic(self.hwnd), "restore", 5)
            # The WPF launcher consumes the native diagnostic on its own pipe.
            if not self.owns(self.hwnd) or (not library and b"iUWP window reused" not in errors.read_bytes()):
                raise AssertionError("second launch did not reuse the original window")

    def minimize(self, value):
        self.post(0x112, 0xF020 if value else 0xF120)  # WM_SYSCOMMAND, SC_MINIMIZE / SC_RESTORE
        self.wait(lambda: bool(user.IsIconic(self.hwnd)) == value, "window visibility", 10)

    def close(self, timeout_ms=30000):
        self.post(0x10)  # WM_CLOSE
        if _winapi.WaitForSingleObject(self.process.handle, timeout_ms):
            raise TimeoutError("window close")
        code = _winapi.GetExitCodeProcess(self.process.handle)
        if code:
            raise AssertionError(f"guest exited with {code}")
        return self.output.read_text(encoding="utf-8", errors="replace")


@contextmanager
def isolated_desktop():
    name = "iUWP-" + uuid.uuid4().hex
    desktop = user.CreateDesktopW(name, None, None, 0, 0x10000000, None)  # GENERIC_ALL
    if not desktop:
        raise ct.WinError(ct.get_last_error())
    # Input and printed pixels use physical client units on scaled displays.
    previous_dpi = user.SetThreadDpiAwarenessContext(-4)  # PER_MONITOR_AWARE_V2
    try:
        if not previous_dpi:
            raise ct.WinError(ct.get_last_error())
        yield name, desktop
    finally:
        if previous_dpi:
            user.SetThreadDpiAwarenessContext(previous_dpi)
        user.CloseDesktop(desktop)


@contextmanager
def desktop_window(command, folder, *, desktop=None):
    if desktop is None:
        with isolated_desktop() as shared:
            with desktop_window(command, folder, desktop=shared) as window:
                yield window
        return

    name, handle = desktop
    output, errors = folder / "stdout.log", folder / "stderr.log"
    process = spawn(command, name, output, errors)
    try:
        with errors.open("rb") as trace:
            yield Window(process, handle, output, trace, name)
    except Exception as exc:
        exc.add_note(output.read_text(encoding="utf-8", errors="replace")[-3000:])
        with errors.open("rb") as trace:
            trace.seek(max(0, errors.stat().st_size - 1500))
            exc.add_note(trace.read().decode(errors="replace"))
        raise
    finally:
        if _winapi.WaitForSingleObject(process.handle, 0):
            _winapi.TerminateProcess(process.handle, 1)
            _winapi.WaitForSingleObject(process.handle, 10000)
        _winapi.CloseHandle(process.handle)


class Lifecycle(unittest.TestCase):
    def installed(self, name, display):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        library, runtime = root / "apps", root / "runtime"
        identifier = "org.ioswine.fixture." + name.lower()
        self.assertEqual(launcher.install(library, BUILD / (name + ".ipa"),
                                          new_only=True, expected_id=identifier), 0)
        home = launcher.location(library, identifier)
        record, bundle = launcher.installation(home, identifier)
        data = launcher.prepare_data(home)
        runtime.mkdir()
        launcher.stage_uikit(bundle, runtime)
        cmd = [args.host, "--window", "--trace", "--bundle-id", identifier, "--display", display,
               "--sysroot", args.sysroot, "--home", data, "--uikit-runtime", runtime, bundle / record["executable"]]
        return root, data, cmd

    def test_layer_stack(self):
        self.layer_stack(False)

    def test_retained_layer_stack(self):
        self.layer_stack(True)

    def test_direct_composition_layers(self):
        self.layer_stack(True, composition=True)

    def layer_stack(self, retained, *, composition=False):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        cmd = [args.host, "--window", "--trace", "--display", "320x480", "--sysroot", args.sysroot,
               BUILD / "present", "retained" if retained else "layers", "update"]
        if composition:
            cmd[1:1] = ["--guest-env", "IUWP_DIRECT_COMPOSITION=1"]
        with desktop_window(cmd, root) as app:
            def painted():
                return b"layers=3 backend=" in (root / "stderr.log").read_bytes()
            app.wait(painted, "window layer stack", 20)
            image = app.client_image()
            w, h = image.size
            for x, expected in ((w // 4, (128, 0, 127)), (3 * w // 4, (32, 144, 8))):
                actual = image.getpixel((x, h // 2))
                self.assertLessEqual(max(abs(a - b) for a, b in zip(actual, expected)), 2, actual)
            app.click()
            def updated():
                pixel = app.client_image().getpixel((3 * w // 4, h // 2))
                return max(abs(a - b) for a, b in zip(pixel, (64, 32, 16))) <= 2
            app.wait(updated, "transparent texel update", 10)
            # Guest syscall traces can be appended to the same stderr line
            # just before a host paint record.
            output = b"\n".join(b"desktop " + line.split(b"desktop ", 1)[1]
                                for line in (root / "stderr.log").read_bytes().splitlines()
                                if b"desktop " in line) + b"\n"
            if retained:
                self.assertIn(b"desktop retained frame=2 base=1 changed=4", output)
            if b"backend=d2d" in output and b"backend=cpu" not in output:
                self.assertIn(b"layers=3 backend=d2d upload=4\n", output.replace(b"\r\n", b"\n"))
            app.close()
        if composition:
            if b"backend=dcomp" not in output:
                self.skipTest(output.decode(errors="replace"))
            self.assertIn(b"DirectComposition adapter=", output)
            self.assertIn(b"layers=3 backend=dcomp upload=4\n", output.replace(b"\r\n", b"\n"))

    def test_list_texture_scroll(self):
        self.list_texture_scroll(False)

    def test_direct_composition_texture_scroll(self):
        self.list_texture_scroll(True)

    def list_texture_scroll(self, composition):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        cmd = [args.host, "--window", "--trace", "--display", "320x480", "--sysroot", args.sysroot,
               BUILD / "present", "viewport", "scroll"]
        if composition:
            cmd[1:1] = ["--guest-env", "IUWP_DIRECT_COMPOSITION=1"]
        with desktop_window(cmd, root) as app:
            app.wait(lambda: b"desktop paint " in (root / "stderr.log").read_bytes(), "initial list paint", 15)

            def image():
                return app.client_image().resize((320, 480))

            for n in range(4):
                if n:
                    app.click()
                stripe = (255, 255, 255) if n & 1 else (0, 255, 0)
                app.wait(lambda: image().getpixel((40, 70)) == stripe, "scroll stripe", 15)
                current = image()
                for y in range(10, 480, 20):
                    expected = (0, 0, 255) if y < 60 or y >= 420 else (
                        (0, 255, 0) if (y // 20 + n) & 1 else (255, 255, 255))
                    self.assertEqual(current.getpixel((40, y)), expected)
                self.assertEqual(current.getpixel((155, 195)),
                                 (255, 0, 0) if n == 1 else current.getpixel((40, 195)))
                self.assertEqual(current.getpixel((155, 215)), current.getpixel((40, 215)))
            output = (root / "stderr.log").read_bytes().replace(b"\r\n", b"\n")
            if composition:
                if b"backend=dcomp" not in output:
                    self.skipTest("DirectComposition hardware is unavailable")
                commits = [line.split(b"retained scroll ", 1)[1] for line in output.splitlines()
                           if b"desktop DirectComposition retained scroll" in line]
                self.assertEqual(commits, [b"rows=340 shift=-20 upload=26000",
                                           b"rows=340 shift=20 upload=26000"])
                self.assertIn(b"layers=1 backend=dcomp upload=460800\n", output)
            elif b"backend=d2d" in output and b"backend=cpu" not in output:
                # 20 new rows and one 10x10 patch per true scroll. A wrong
                # offset must instead fall back to the entire changed area.
                self.assertEqual(output.count(b"layers=1 backend=d2d upload=26000\n"), 2)
                self.assertIn(b"layers=1 backend=d2d upload=460800\n", output)
            app.post(0x201, 1, app.point(.5, .7))
            app.post(0x200, 1, app.point(.5, .5))
            green, white = (0, 255, 0), (255, 255, 255)
            app.wait(lambda: image().getpixel((40, 70)) == green, "acknowledged pan", 5)
            app.post(0x200, 1, app.point(.5, .6))
            app.wait(lambda: image().getpixel((40, 95)) == green, "reverse preview", 5)
            # Of the 30 exposed rows only the nearest 20 were visible
            # before the pan. The other ten should retain the green gutter.
            current = image()
            self.assertEqual(current.getpixel((40, 65)), green)
            self.assertEqual(current.getpixel((40, 75)), white)
            app.post(0x1F)
            app.wait(lambda: image().getpixel((40, 75)) == green, "cancel reverse", 5)
            app.close()

    def test_live_drag(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        cmd = [args.host, "--window", "--trace", "--display", "320x480", "--sysroot", args.sysroot,
               BUILD / "present", "viewport", "live"]
        with desktop_window(cmd, root) as app:
            def red(y):
                r, g, b = app.client_image().resize((320, 480)).getpixel((160, y))
                return r > 240 and max(g, b) < 15

            app.wait(lambda: red(248), "initial list", 20)
            app.post(0x201, 1, app.point(.5, .7))
            app.post(0x200, 1, app.point(.5, .5))
            app.wait(lambda: red(208), "live frame without double movement", 5)
            # Still above the initial press, but below the acknowledged move.
            app.post(0x200, 1, app.point(.5, .6))
            app.wait(lambda: red(226), "reverse from guest position", 3)
            app.post(0x200, 1, app.point(.5, .35))
            app.wait(lambda: red(184), "continued upward preview", 3)
            app.post(0x1F)
            app.wait(lambda: red(208), "cancel restores latest frame", 3)
            app.close()

    def test_list_preview(self):
        self.list_preview(False)

    def test_direct_composition_list_preview(self):
        self.list_preview(True)

    def test_layer_server_list_preview(self):
        self.list_preview(True, subtree=True)

    def list_preview(self, composition, *, subtree=False):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        cmd = [args.host, "--window", "--trace", "--display", "320x480", "--sysroot", args.sysroot,
               BUILD / "present", "viewport"]
        if subtree:
            cmd[1:1] = ["--guest-env", "IUWP_LAYER_SERVER=1"]
            cmd.append("tree")
        elif composition:
            cmd[1:1] = ["--guest-env", "IUWP_DIRECT_COMPOSITION=1"]
        with desktop_window(cmd, root) as app:
            output = root / "stderr.log"
            app.wait(lambda: b"desktop paint " in output.read_bytes(), "initial list paint", 15)
            if subtree:
                self.assertIn(b"desktop subtree frame=1 viewport=60..420 rounded=0 attached=1", output.read_bytes())
            if composition and b"backend=dcomp" not in output.read_bytes():
                self.skipTest("DirectComposition hardware is unavailable")

            def list_commits(shift, upload=0):
                marker = (f"desktop DirectComposition list frame=1 shift={shift} rows=402 "
                          f"animation_ms=0 list_upload={upload} upload=").encode()
                return output.read_bytes().count(marker + (b"" if upload else b"0"))

            if subtree:
                self.assertTrue(list_commits(0, 402 * 320 * 4))

            def image():
                return app.client_image().resize((320, 480))

            def red(y):
                r, g, b = image().getpixel((160, y))
                return r > 240 and max(g, b) < 15

            app.wait(lambda: red(248), "initial list", 20)
            app.post(0x201, 1, app.point(.5, .7))
            app.post(0x200, 1, app.point(.5, .3))
            app.wait(lambda: red(224), "bounded drag preview", 5)
            current = image()
            for y in (30, 450):
                self.assertEqual(current.getpixel((160, y)), (0, 0, 255))
            self.assertFalse(red(248))
            self.assertEqual(current.getpixel((160, 402)), (255, 0, 255))
            self.assertEqual(current.getpixel((160, 414)), (0, 255, 255))
            line = b"desktop DirectComposition preview commit="
            def preview(shift, upload):
                expected = f"shift={shift} upload={upload}".encode()
                return sum(line in row and row.endswith(expected)
                           for row in output.read_bytes().splitlines())
            if subtree:
                app.wait(lambda: list_commits(-24), "negative subtree shift without upload", 5)
            elif composition:
                app.wait(lambda: preview(-24, 53760), "negative preview and edge texture upload", 5)
            # Reverse while still held. The top strip blends over white.
            app.post(0x200, 1, app.point(.5, .8))
            app.wait(lambda: red(266), "reverse preview", 5)
            self.assertEqual(image().getpixel((160, 70)), (127, 255, 127))
            if composition:
                app.wait(lambda: preview(18, 0), "positive preview using the retained edge texture", 5)
                if subtree:
                    self.assertTrue(list_commits(18))
                paint = b"desktop paint 320x480 layers=2 backend=dcomp upload=0"
                repaints = output.read_bytes().count(paint)
                commits = preview(18, 0)
                self.assertTrue(user.InvalidateRect(app.hwnd, None, False))
                app.wait(lambda: output.read_bytes().count(paint) > repaints, "unchanged preview paint", 5)
                self.assertEqual(preview(18, 0), commits)
                frame = wt.RECT()
                width, height = app.client_size()
                # The existing client can already be 480x720 at 150% DPI.
                resized = width * 4 // 5, height * 4 // 5
                self.assertTrue(user.GetWindowRect(app.hwnd, ct.byref(frame)))
                flags = 0x16  # SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
                self.assertTrue(user.SetWindowPos(app.hwnd, None, 0, 0, resized[0] + frame.right - frame.left - width,
                                                  resized[1] + frame.bottom - frame.top - height, flags))
                app.wait(lambda: app.client_size() == resized, "resize during DirectComposition preview", 5)
                app.wait(lambda: red(248), "resize cancels stale preview", 5)
                app.post(0x201, 1, app.point(.5, .7))
                app.post(0x200, 1, app.point(.5, .3))
                app.wait(lambda: red(224), "new preview fits the resized window", 5)
                app.wait(lambda: preview(-24, 0), "resized preview uses the retained edge texture", 5)
                self.assertEqual(image().getpixel((160, 414)), (0, 255, 255))
                self.assertEqual(image().getpixel((160, 30)), (0, 0, 255))
            if subtree:
                restores = list_commits(0)
            app.post(0x1F)  # WM_CANCELMODE must restore the original texture.
            app.wait(lambda: red(248), "cancel drag preview", 5)
            if subtree:
                app.wait(lambda: list_commits(0) > restores, "restore subtree without upload", 5)
            app.click()
            app.wait(lambda: image().getpixel((160, 300))[0] < 200, "overlay", 5)
            overlay = image()
            self.assertEqual(overlay.getpixel((40, 80)), (255, 255, 0))
            self.assertEqual(overlay.getpixel((160, 300)), (0, 255, 0))
            self.assertEqual(overlay.getpixel((100, 180)), (255, 255, 255))
            trace = output.read_bytes().replace(b"\r\n", b"\n")
            if b"backend=d2d" in trace and b"backend=cpu" not in trace:
                # Two 10x10 BGRA patches, including one across a band boundary.
                self.assertIn(b"layers=2 backend=d2d upload=800\n", trace)
            app.post(0x201, 1, app.point(.5, .7))
            app.post(0x200, 1, app.point(.5, .3))
            if subtree:
                # The overlay intersects the viewport. Force a paint while
                # held and verify neither the overlay nor the row moved.
                paints = trace.count(b"desktop paint ")
                self.assertTrue(user.InvalidateRect(app.hwnd, None, False))
                app.wait(lambda: output.read_bytes().count(b"desktop paint ") > paints, "occluded list paint", 5)
                self.assertTrue(image().tobytes() == overlay.tobytes(), "occluded preview changed pixels")
                self.assertNotIn(b"DirectComposition list frame=2 ", output.read_bytes())
            app.post(0x202, 0, app.point(.5, .3))
            if subtree:
                # The new subtree disagrees with the guest. Keep the window
                # pixels and use a packed-edge preview instead of mounting it.
                app.wait(lambda: b"subtree frame=3 viewport=60..420 rounded=0 attached=0" in output.read_bytes(),
                         "mismatched subtree rejected", 5)
                app.wait(lambda: image().getpixel((160, 300)) == (255, 255, 255), "overlay removed", 5)
                self.assertEqual(image().getpixel((160, 162)), (255, 255, 255))
                app.post(0x201, 1, app.point(.5, .7))
                app.post(0x200, 1, app.point(.5, .3))
                app.wait(lambda: preview(-24, 53760), "packed-edge fallback", 5)
                self.assertTrue(red(224))
                self.assertEqual(image().getpixel((160, 414)), (0, 255, 255))
                self.assertNotIn(b"DirectComposition list frame=3 ", output.read_bytes())
                app.post(0x1F)
                app.wait(lambda: red(248), "cancel packed-edge fallback", 5)
            # The HWND stays open after this guest exits with its last frame.
            app.wait(lambda: b"exit[1] 0 -> 0" in (root / "stderr.log").read_bytes(), "guest exit", 5)
            self.assertTrue(red(248))
            self.assertFalse(red(224))
            app.close()

    def test_print_client(self):
        self.print_client(False)

    def test_retained_window(self):
        self.print_client(True)

    def print_client(self, retained):
        root, _, cmd = self.installed("TapLamp", "320x480")
        if retained:
            cmd[1:1] = ["--guest-env", "IUWP_RETAINED_WINDOWS=1"]
        with desktop_window(cmd, root) as app:
            app.marker(b"frame submitted")
            # Match the guest's height and leave exactly 80 pixels on each
            # side. Measure any DPI-dependent non-client borders separately.
            frame = wt.RECT()
            width, height = app.client_size()
            self.assertTrue(user.GetWindowRect(app.hwnd, ct.byref(frame)))
            flags = 0x16  # SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
            self.assertTrue(user.SetWindowPos(app.hwnd, None, 0, 0, 480 + frame.right - frame.left - width,
                                              480 + frame.bottom - frame.top - height, flags))
            app.wait(lambda: app.client_size() == (480, 480), "resize", 10)

            def check_lamp(color):
                # GetClientRect can already report the new size while
                # PrintWindow still returns the pre-resize surface.
                def resized_lamp():
                    image = app.client_image()
                    return image.getpixel((120, 120)) == color and image.getbbox() == (80, 0, 400, 480)
                app.wait(resized_lamp, "lamp color and letterbox", 10)

            check_lamp((0, 0, 255))
            app.click(.05, .4)  # The black margin must not trigger the lamp.
            app.click(.5, .4)
            app.marker(b"frame submitted")
            check_lamp((255, 255, 0))
            if retained:
                def reused():
                    return any(line.startswith(b"desktop retained frame=") and line.endswith(b"changed=0")
                               for line in (root / "stderr.log").read_bytes().splitlines())
                app.wait(reused, "unchanged signed UIKit follow-up", 12)
            output = app.close()
        self.assertEqual(output.count("touchUpInside"), 1)
        self.assertIn("TapLamp: touchUpInside -> ON", output)
        # Frame uploads, pointer polls and shutdown share a task-local send right.
        trace = (root / "stderr.log").read_bytes()
        self.assertEqual(trace.count(b" lookup=org.iuwp.display"), 1)
        if retained:
            draws = [line for line in trace.splitlines() if line.startswith(b"desktop retained frame=")]
            self.assertTrue(any(line.endswith(b"changed=1") for line in draws), draws)

    def test_dialog_actions(self):
        root, _, cmd = self.installed("DialogProbe", "360x780")
        expected = []
        with desktop_window(cmd, root) as app:
            app.marker(b"frame submitted")

            def screenshot():
                # Normalize actual printed client pixels across monitor DPIs.
                return app.client_image().resize((360, 780))

            def visible(image, title, actions):
                def label(y):
                    return image.crop((130, y - 11, 230, y + 11))

                # A white sheet title is legible even against the original
                # black button. Check that the material itself is visible.
                shade = image.getpixel((70, title))
                if max(shade) - min(shade) > 8 or not 15 < min(shade) < 250:
                    return False
                low, high = label(title).convert("L").getextrema()
                return high - low > 100 and all(
                    sum(n for n, (r, g, b) in label(y).getcolors(2200)
                        if b > r + 90 and b > g + 50 and g > 60) > 40 for y in actions)

            # Probe both halves outside the labels but inside each overlay.
            colors = [(0, 0, 255), (0, 0, 0)]

            def restored():
                image = screenshot()
                return [image.getpixel((70, y)) for y in (345, 679)] == colors

            app.wait(restored, "initial dialog buttons", 15)
            for index, (kind, trigger, title, actions) in enumerate((
                    ("alert", .25, 345, (398, 443)), ("sheet", .75, 628, (679, 745)))):
                for y, choice, color in zip(actions, ("Apply", "Cancel"), ((0, 255, 0), (255, 255, 0))):
                    app.click(.5, trigger)
                    app.marker(b"pointer up")
                    app.wait(lambda: visible(screenshot(), title, actions), f"{kind} title and actions", 30)
                    if choice == "Apply":
                        screenshot().save(BUILD / f"DialogProbe-{kind}.png")
                    app.click(.5, y / 780)
                    app.marker(b"pointer up")
                    colors[index] = color
                    app.wait(restored, f"{kind} dismissed after {choice}", 30)
                    expected.extend([f"DialogProbe: {kind} presented", f"DialogProbe: {kind} -> {choice}"])
            output = app.close()
        self.assertEqual([line for line in output.splitlines() if line.startswith("DialogProbe:")], expected)

    def test_window_typing(self):
        root, _, cmd = self.installed("EditProbe", "360x780")
        with desktop_window(cmd, root) as app:
            app.marker(b"frame submitted")
            app.click(.2, .4)
            app.marker(b"pointer up")
            app.marker(b"frame submitted")
            for _ in range(2):
                app.marker(b"idle frame submitted after input")
            # Adjacent WM_CHAR messages may be combined into a single edit.
            # Flush the word before testing the UTF-16 pair and backspace.
            for letter in "Mango":
                app.post(0x102, ord(letter), 1)
            app.marker(b"frame submitted")
            app.marker(b"idle frame submitted after input")
            for unit in (0xd83d, 0xde42, 8):
                app.post(0x102, unit, 1)
            app.marker(b"frame submitted")
            app.marker(b"idle frame submitted after input")
            # Move in the real window, delete the last letter forward, and
            # insert it again. The field must recover the exact fixture.
            app.post(0x100, 0x25, 1)  # WM_KEYDOWN, VK_LEFT
            app.post(0x100, 0x2E, 1)  # VK_DELETE
            app.post(0x102, ord("o"), 1)
            app.marker(b"frame submitted")
            app.marker(b"idle frame submitted after input")
            output = app.close()
        edits = [line.split("textLength=")[1] for line in output.splitlines()
                 if line.startswith("EditProbe: edit field=destination ")]
        self.assertEqual(edits[-5:], ["5 matchesFixture=1", "7 matchesFixture=0",
                                     "5 matchesFixture=1", "4 matchesFixture=0",
                                     "5 matchesFixture=1"], output)

    def test_modal_motion(self):
        root, _, cmd = self.installed("ModalProbe", "360x780")
        expected = []
        with desktop_window(cmd, root) as app:
            app.marker(b"frame submitted")
            width, height = app.client_size()

            def buttons():
                image = app.client_image()
                return (image.getpixel((width // 8, height // 4)) == (0, 0, 255) and
                        image.getpixel((width // 8, height * 3 // 4)) == (0, 0, 0))

            app.wait(buttons, "initial modal buttons", 15)
            for style, trigger in (("sheet", .25), ("full", .75)):
                # Adapt ioswine tools/sheet_motion.py (MIT, Copyright (c) 2026
                # ioswine contributors, see third_party/ioswine/LICENSE).
                # Require two columns to agree to exclude rounded corners and labels.
                def matches(r, g, b):
                    if style == "sheet":
                        return r > 230 and 98 < g < 155 and b < 26
                    return 102 < r < 155 and g < 26 and 102 < b < 155

                for direction, target in (("present", trigger), ("dismiss", .6)):
                    edges, frames = [], {}

                    def observe():
                        image = app.client_image()
                        self.assertEqual(image.size, (width, height))
                        pixels = image.load()
                        columns = (width // 4, width // 2, width * 3 // 4)
                        edge = next((y for y in range(height)
                                     if sum(matches(*pixels[x, y]) for x in columns) >= 2), height)
                        if not edges or edges[-1] != edge:
                            edges.append(edge)
                            frames[edge] = image

                    observe()
                    app.click(.5, target)
                    app.marker(b"pointer up")
                    app.marker(b"idle frame submitted after input", observe)
                    app.marker(b"idle frame submitted after input")
                    observe()
                    print(f"ModalProbe {style} {direction} y={edges}")
                    closed, opened = (edges[0], edges[-1]) if direction == "present" else (edges[-1], edges[0])
                    self.assertEqual(closed, height, edges)
                    self.assertTrue(.035 <= opened / height <= .18 if style == "sheet" else opened <= 1, edges)
                    middle = min(edges, key=lambda y: abs(y - (closed + opened) / 2))
                    self.assertTrue(.1 <= (middle - opened) / (closed - opened) <= .9,
                                    (style, direction, edges))
                    frames[middle].save(BUILD / f"ModalProbe-{style}-{direction}.png")
                    expected.extend(f"ModalProbe: {direction} {style} {event}" for event in ("call", "done"))
                self.assertTrue(buttons())
            output = app.close()
        events = [line for line in output.splitlines() if line.startswith("ModalProbe: ") and " t_ms=" in line]
        self.assertEqual([line.partition(" t_ms=")[0] for line in events], expected, output)
        self.assertTrue(all(line.endswith(" anims=1") for line in events), output)

    def test_close_after_frame(self):
        root, data, cmd = self.installed("SceneLifecycleProbe", "320x480")
        cmd.remove("--window")
        checkpoint = data / "Documents/SceneLifecycleProbe-page.txt"

        def capture(name, *options):
            frame = root / (name + ".bmp")
            p = subprocess.run([cmd[0], "--frame", frame, *options, *cmd[1:]],
                               capture_output=True, timeout=185)
            self.assertEqual(p.returncode, 0, p.stderr[-1500:])
            with Image.open(frame) as raw:
                self.assertEqual(raw.size, (320, 480))
                return raw.convert("RGB").tobytes(), p

        initial, fast = capture("initial")
        self.assertFalse(checkpoint.exists())
        self.assertNotIn(b"iUWPUIKit background", fast.stderr)
        selected, closed = capture("selected", "--tap", "0.5,0.5", "--close-after-frame")
        self.assertNotEqual(initial, selected)
        self.assertEqual(checkpoint.read_bytes(), b"B")
        self.assertEqual(closed.stderr.count(b"iUWPUIKit background"), 1)
        self.assertEqual(closed.stderr.count(b"iUWPUIKit terminate"), 1)
        self.assertEqual(closed.stdout.count(b"outcome=file-written page=B"), 1)
        self.assertLess(closed.stdout.index(b"outcome=file-written page=B"),
                        closed.stdout.index(b"event=appWillTerminate"))
        restored, reopened = capture("restored", "--close-after-frame")
        self.assertIn(b"outcome=file-restored page=B", reopened.stdout)
        self.assertNotIn(b"event=tap ", reopened.stdout)
        self.assertTrue(restored == selected, "restored page differs from the final foreground frame")

    def test_minimize_restore_close(self):
        root, data, cmd = self.installed("SceneLifecycleProbe", "320x480")
        checkpoint = data / "Documents/SceneLifecycleProbe-page.txt"
        frame = b"frame submitted"
        # Compare the actual shell link property to the host's OS readback.
        identifier = cmd[cmd.index("--bundle-id") + 1]
        script = """
            $ErrorActionPreference = 'Stop'
            $link = Join-Path $env:IUWP_TEST_ROOT 'probe.lnk'
            & ./tools/desktop-shortcut.ps1 -Identifier $env:IUWP_TEST_ID -Output $link -Library (
                Join-Path $env:IUWP_TEST_ROOT 'apps')
            $shell = New-Object -ComObject Shell.Application
            $shell.NameSpace($env:IUWP_TEST_ROOT).ParseName('probe.lnk').ExtendedProperty('System.AppUserModel.ID')
        """
        identity = subprocess.check_output(["pwsh", "-NoProfile", "-Command", script], cwd=BUILD.parent,
                                           env=dict(os.environ, IUWP_TEST_ROOT=str(root),
                                                    IUWP_TEST_ID=identifier), timeout=30).strip()
        self.assertTrue(identity.startswith(b"iUWP.App."), identity)
        # A close during cold launch cannot rely on a scene or input timer.
        with desktop_window(cmd, root) as app:
            app.close(timeout_ms=8000)
        self.assertIn(b"desktop app-id=" + identity, (root / "stderr.log").read_bytes().splitlines())
        self.assertFalse(checkpoint.exists())
        cmd.insert(1, "--reuse-window")
        with desktop_window(cmd, root) as app:
            app.marker(frame)
            # Unlike a scripted tap, a real click spans several input polls.
            point = app.point(.5, .5)
            app.post(0x201, 1, point)
            app.marker(b"pointer down")
            time.sleep(.1)
            app.post(0x202, 0, point)
            app.marker(b"pointer up")
            app.marker(frame)
            # Check that the short burst ends and normal idle sampling resumes.
            for _ in range(3):
                app.marker(b"idle frame submitted")
            trace = (root / "stderr.log").read_bytes()
            press = trace.split(b"iUWPUIKit pointer down", 1)[1].split(b"iUWPUIKit pointer up", 1)[0]
            self.assertNotIn(b"frame submitted", press)
            self.assertEqual(trace.count(b"iUWPUIKit idle frame submitted after input"), 2)
            self.assertFalse(checkpoint.exists())
            app.minimize(True)
            app.marker(b"background")
            app.wait(lambda: checkpoint.exists() and checkpoint.read_bytes() == b"B", "saving B", 30)
            app.minimize(False)
            app.marker(b"active")
            app.marker(frame)
            # Holding the mouse still must eventually show the pressed state
            # before release, even though quick clicks coalesce.
            app.post(0x201, 1, point)
            app.marker(b"pointer down")
            app.marker(frame)
            app.post(0x202, 0, point)
            app.marker(b"pointer up")
            app.marker(frame)
            self.assertEqual(checkpoint.read_bytes(), b"B")
            first = app.close()
        self.assertEqual(checkpoint.read_bytes(), b"C")
        self.assertIn("outcome=file-missing page=A", first)
        self.assertEqual(first.count("outcome=file-written"), 2, first)
        self.assertIn("outcome=file-written page=B", first)
        self.assertIn("outcome=file-written page=C", first)
        events = [line.split("event=")[1].split()[0] for line in first.splitlines() if " event=" in line]
        cycle = ["sceneWillEnterForeground", "sceneDidBecomeActive", "tap",
                 "sceneWillResignActive", "sceneDidEnterBackground"]
        self.assertEqual([e for e in events if e in cycle or e == "willConnect"],
                         ["willConnect"] + cycle * 2, first)
        self.assertIn("event=tap count=1 activation=0 page=B", first)
        self.assertIn("event=tap count=2 activation=0 page=C", first)
        self.assertEqual(first.count("event=appWillTerminate "), 1)
        self.assertLess(first.index("outcome=file-written page=C"), first.index("event=appWillTerminate"))
        # Reinstall before opening the new version. Its bundle directory changes.
        self.assertEqual(launcher.install(root / "apps", BUILD / "SceneLifecycleProbe.ipa",
                                          expected_id=identifier), 0)
        record, bundle = launcher.installation(data.parent, identifier)
        self.assertNotEqual(cmd[-1], bundle / record["executable"])
        cmd[-1] = bundle / record["executable"]
        with desktop_window(cmd, root) as app:
            app.marker(frame)
            app.minimize(True)
            app.marker(b"background")
            reopened = app.close()
        self.assertIn(b"desktop app-id=" + identity, (root / "stderr.log").read_bytes().splitlines())
        self.assertIn("outcome=file-restored page=C", reopened)
        self.assertIn("event=sceneDidBecomeActive count=1 activation=0 page=C", reopened)
        self.assertNotIn("event=tap ", reopened)
        self.assertEqual(reopened.count("event=appWillTerminate "), 1)
        self.assertEqual(reopened.count("event=sceneDidEnterBackground "), 1)
        self.assertEqual(reopened.count("outcome=file-written page=C"), 1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[__file__, *remaining])
