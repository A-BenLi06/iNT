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
user.GetWindowRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
user.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT]
user.IsIconic.argtypes = [wt.HWND]
user.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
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
    def __init__(self, process, desktop, output, trace):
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

    def wait(self, ready, stage, timeout=180):
        end = time.monotonic() + timeout
        while not ready():
            if _winapi.WaitForSingleObject(self.process.handle, 50) == 0:
                raise AssertionError(f"guest exited during {stage}")
            if time.monotonic() >= end:
                raise TimeoutError(stage)

    def marker(self, name):
        # Guest stdout can be buffered until exit. Consume each bridge trace
        # once, including a marker that spans two reads.
        token = b"iUWPUIKit " + name

        def seen():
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

    def drag(self, start, end):
        self.post(0x201, 1, self.point(*start))
        for i in range(1, 11):
            time.sleep(0.035)
            pt = self.point(*(a + (b - a) * i / 10 for a, b in zip(start, end)))
            self.post(0x200 if i < 10 else 0x202, int(i < 10), pt)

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
def desktop_window(command, folder):
    name = "iUWP-" + uuid.uuid4().hex
    desktop = user.CreateDesktopW(name, None, None, 0, 0x10000000, None)  # GENERIC_ALL
    if not desktop:
        raise ct.WinError(ct.get_last_error())
    output, errors = folder / "stdout.log", folder / "stderr.log"
    # Use the host's per-monitor awareness so input coordinates and printed
    # pixels both use physical client units on a scaled display.
    previous_dpi = user.SetThreadDpiAwarenessContext(-4)  # PER_MONITOR_AWARE_V2
    try:
        if not previous_dpi:
            raise ct.WinError(ct.get_last_error())
        process = spawn(command, name, output, errors)
        try:
            with errors.open("rb") as trace:
                yield Window(process, desktop, output, trace)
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
    finally:
        if previous_dpi:
            user.SetThreadDpiAwarenessContext(previous_dpi)
        user.CloseDesktop(desktop)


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

    def test_print_client(self):
        root, _, cmd = self.installed("TapLamp", "320x480")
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
                app.wait(lambda: app.client_image().getpixel((120, 120)) == color, "lamp color", 10)
                self.assertEqual(app.client_image().getbbox(), (80, 0, 400, 480))

            check_lamp((0, 0, 255))
            app.click(.05, .4)  # The black margin must not trigger the lamp.
            app.click(.5, .4)
            app.marker(b"frame submitted")
            check_lamp((255, 255, 0))
            output = app.close()
        self.assertEqual(output.count("touchUpInside"), 1)
        self.assertIn("TapLamp: touchUpInside -> ON", output)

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
            output = app.close()
        edits = [line.split("textLength=")[1] for line in output.splitlines()
                 if line.startswith("EditProbe: edit field=destination ")]
        self.assertEqual(edits[-3:], ["5 matchesFixture=1", "7 matchesFixture=0",
                                     "5 matchesFixture=1"], output)

    def test_minimize_restore_close(self):
        root, data, cmd = self.installed("SceneLifecycleProbe", "320x480")
        checkpoint = data / "Documents/SceneLifecycleProbe-page.txt"
        frame = b"frame submitted"
        # A close during cold launch cannot rely on a scene or input timer.
        with desktop_window(cmd, root) as app:
            app.close(timeout_ms=8000)
        self.assertFalse(checkpoint.exists())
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
        with desktop_window(cmd, root) as app:
            app.marker(frame)
            app.minimize(True)
            app.marker(b"background")
            reopened = app.close()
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
