"""Exercise the Win32 file dialog and the desktop host's background refusal."""
import _winapi
import argparse
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import subprocess
import tempfile
import unittest

from ipa import BUILD, HOST, ROOT, launcher
from lifecycle import desktop_window, enum_proc, user


user.EnumThreadWindows.argtypes = [wt.DWORD, enum_proc, wt.LPARAM]
user.EnumChildWindows.argtypes = [wt.HWND, enum_proc, wt.LPARAM]
user.GetWindow.argtypes = [wt.HWND, wt.UINT]
user.GetWindow.restype = wt.HWND
user.GetDlgCtrlID.argtypes = [wt.HWND]
user.IsWindow.argtypes = [wt.HWND]
user.IsWindowVisible.argtypes = [wt.HWND]
user.IsWindowEnabled.argtypes = [wt.HWND]
user.SendMessageTimeoutW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM, wt.UINT, wt.UINT,
                                     ct.POINTER(ct.c_size_t)]
user.SendMessageTimeoutW.restype = ct.c_ssize_t


def choose(app, path=None, *, last=False):
    """Address only the modal dialog on this private process's UI thread."""
    def matches(hwnd, kind):
        pid = wt.DWORD()
        tid = user.GetWindowThreadProcessId(hwnd, ct.byref(pid))
        if tid != app.process.tid or pid.value != app.process.pid:
            return False
        name = ct.create_unicode_buffer(64)
        user.GetClassNameW(hwnd, name, len(name))
        return name.value == kind and user.IsWindowVisible(hwnd) and user.IsWindowEnabled(hwnd)

    controls = {}
    action = 1 if path else 2  # IDOK / IDCANCEL

    @enum_proc
    def child(hwnd, unused):
        if matches(hwnd, "Edit") and user.GetDlgCtrlID(hwnd) == 1148:  # cmb13, file name
            controls["edit"] = hwnd
        if matches(hwnd, "Button") and user.GetDlgCtrlID(hwnd) == action:
            controls["button"] = hwnd
        return True

    @enum_proc
    def visit(hwnd, unused):
        if matches(hwnd, "#32770") and user.GetWindow(hwnd, 4) == app.hwnd:  # GW_OWNER
            controls["dialog"] = hwnd
            user.EnumChildWindows(hwnd, child, 0)
        return True

    def ready():
        controls.clear()
        user.EnumThreadWindows(app.process.tid, visit, 0)
        return app.owns(app.hwnd) and "button" in controls and "edit" in controls

    app.wait(ready, "private file dialog", 30)
    if path:
        def message(msg, size, buffer):
            result = ct.c_size_t()
            if not matches(controls["edit"], "Edit"):
                raise AssertionError("lost the file name field")
            if not user.SendMessageTimeoutW(controls["edit"], msg, size, ct.addressof(buffer),
                                            2, 5000, ct.byref(result)):
                raise ct.WinError(ct.get_last_error())
            return result.value

        value = ct.create_unicode_buffer(str(path))
        actual = ct.create_unicode_buffer(len(value) + 1)
        # WM_SETTEXT and WM_GETTEXT use the Unicode entry point across processes.
        if not message(0x0c, 0, value) or not message(0x0d, len(actual), actual) or actual.value != value.value:
            raise AssertionError("file name field did not match the test selection")
    button = controls["button"]
    if not matches(button, "Button") or not user.PostMessageW(button, 0xf5, 0, 0):  # BM_CLICK
        raise AssertionError("could not activate the private dialog button")
    # The final click exits the probe. Let the caller check its exit status
    # directly so a fast exit cannot race the dialog destruction check.
    if not last:
        app.wait(lambda: not user.IsWindow(controls["dialog"]), "dialog dismissal", 30)


class WindowPicker(unittest.TestCase):
    def build_fixture(self, root):
        exe = root / "picker.exe"
        zig = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
        target = "aarch64-windows-gnu" if HOST.name == "iuwp-arm64.exe" else "x86_64-windows-gnu"
        subprocess.run([zig, "c++", "-target", target, "-std=c++20", "-O1", "-municode",
                        ROOT / "tests/window_picker.cpp", "-lbcrypt", "-lntdll", "-luser32", "-lole32",
                        "-lshell32", "-luuid", "-o", exe], check=True)
        return exe

    def test_shell(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        exe = self.build_fixture(root)
        home = root / "应用 数据"
        home.mkdir()
        png = root / "测试 照片.PNG"
        encoded = ROOT / "third_party/ioswine/PhotoPickerProbe/pixel.inc"
        pixel = bytes(int(x, 16) for x in encoded.read_text().split(","))
        png.write_bytes(pixel)
        first, second = root / "1 文档.txt", root / "2 文档.txt"
        first.write_bytes(b"first text")
        second.write_bytes(b"second text")
        excess = [root / f"{i}.txt" for i in range(17)]
        for path in excess:
            path.touch()
        with desktop_window([exe, home, png, first, second], root) as app:
            choose(app, png)
            choose(app)
            choose(app, f'"{first}" "{second}"')
            choose(app, " ".join(f'"{path}"' for path in excess))
            choose(app, last=True)
            self.assertEqual(_winapi.WaitForSingleObject(app.process.handle, 10000), 0)
            self.assertEqual(_winapi.GetExitCodeProcess(app.process.handle), 0)
            result = app.output.read_text(encoding="utf-8").splitlines()
        files = list((home / "tmp/Inbox").glob("*/*"))
        self.assertEqual(len(files), 3)
        self.assertEqual(len(result), 3)
        for source, guest in zip((png, first, second), result):
            copy, = (p for p in files if p.name == source.name)
            self.assertEqual(guest, "/Data/" + copy.relative_to(home).as_posix())
            self.assertEqual(copy.read_bytes(), source.read_bytes())
        self.assertEqual(png.read_bytes(), pixel)

    def test_drop(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        exe = self.build_fixture(root)
        home, other = root / "应用 数据", root / "other"
        home.mkdir()
        other.mkdir()
        first, second = root / "1 文档.txt", root / "2 文档.txt"
        first.write_bytes(b"first text")
        second.write_bytes(b"second text")
        with desktop_window([exe, "--drop", home, first, second], root) as app:
            self.assertEqual(_winapi.WaitForSingleObject(app.process.handle, 10000), 0)
            self.assertEqual(_winapi.GetExitCodeProcess(app.process.handle), 0)
            result = app.output.read_text(encoding="utf-8").splitlines()
        files = list((home / "Documents/Inbox").glob("*/*"))
        self.assertEqual(len(files), 2)
        self.assertEqual(len(result), 2)
        self.assertFalse((home / "tmp").exists())
        self.assertFalse(list(other.iterdir()))
        for source, guest in zip((first, second), result):
            contents = source.read_bytes()
            copy = home / guest.removeprefix("/Data/")
            self.assertIn(copy, files)
            self.assertEqual(copy.name, source.name)
            self.assertEqual(copy.read_bytes(), contents)
            copy.write_bytes(b"edited copy")
            self.assertEqual(source.read_bytes(), contents)

    def test_background(self):
        # A noninteractive desktop has no foreground window. The production
        # host must refuse both requests and return control to the app.
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        library, runtime = root / "apps", root / "runtime"
        identifier = "org.ioswine.fixture.photopickerprobe"
        self.assertEqual(launcher.install(library, BUILD / "PhotoPickerProbe.ipa",
                                          new_only=True, expected_id=identifier), 0)
        home = launcher.location(library, identifier)
        record, bundle = launcher.installation(home, identifier)
        data = launcher.prepare_data(home)
        runtime.mkdir()
        launcher.stage_uikit(bundle, runtime)
        cmd = [args.host, "--window", "--trace", "--bundle-id", identifier, "--display", "360x780",
               "--sysroot", args.sysroot, "--home", data, "--uikit-runtime", runtime, bundle / record["executable"]]
        with desktop_window(cmd, root) as app:
            app.marker(b"frame submitted")
            for y in (.25, .75):
                app.click(.5, y)
                app.marker(b"pointer up")
                app.marker(b"photo request completed")
                app.marker(b"idle frame submitted")
            output = app.close()
        self.assertIn("modern callback=1 open=1 current=1 results=0", output)
        self.assertIn("legacy cancel callback=2 open=2 current=1", output)
        self.assertIn("legacy dismissed open=2 restored=1", output)
        self.assertEqual(output.count("callback="), 2)
        self.assertNotIn("provider open=", output)
        self.assertFalse((data / "tmp/Inbox").exists())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[__file__, *remaining])
