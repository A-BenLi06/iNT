"""Private group containers and Foundation suite persistence on a local iOS system root."""
import argparse
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile
import unittest

from ipa import ROOT, HOST, BUILD, launcher
from ld64 import linker
from taplamp import SOURCE, ZIG


class Groups(unittest.TestCase):
    def runtime(self, base, app):
        runtime = base / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(app, runtime)
        if args.bridge:
            shutil.copyfile(args.bridge, runtime / "iUWPUIKit.dylib")
        return runtime

    def test_suite_close(self):
        base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        app = base / "ControlProbe.app"
        app.mkdir()
        probe, shared = SOURCE / "ControlProbe", SOURCE / "TapLamp"
        shutil.copyfile(probe / "Info.plist", app / "Info.plist")
        identifier = plistlib.loads((app / "Info.plist").read_bytes())["CFBundleIdentifier"]
        exe, obj = app / "ControlProbe", base / "close.o"
        subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-nostdlib",
                        "-fno-stack-protector", "-fblocks", "-O2", "-fobjc-arc", "-c",
                        ROOT / "tests/guest/group_close.m", "-o", obj], check=True)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, obj, probe / "UIKit.tbd",
                        ROOT / "tests/system/bridge.tbd", ROOT / "tests/system/Foundation.tbd",
                        probe / "libobjc.tbd", shared / "CoreFoundation.tbd", shared / "libSystem.tbd"], check=True)
        runtime = self.runtime(base, app)
        home = launcher.prepare_data(base)
        group = "group.app.ish.iSH"
        prefs = home / "Library/Preferences" / (group + ".plist")
        prefs.write_bytes(plistlib.dumps({"iUWPGroupTest": "before", "other": 42}))
        result = subprocess.run([args.host, "--sysroot", args.sysroot, "--home", home,
                                 "--uikit-runtime", runtime, "--bundle-id", identifier,
                                 "--guest-env", "IUWP_PRIVATE_APP_GROUP=" + group, "--display", "320x480",
                                 "--frame", base / "frame.bmp", "--close-after-frame", "--trace", exe],
                                timeout=90, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr[-1200:])
        self.assertIn(b"iUWPUIKit terminate", result.stderr)
        self.assertEqual(plistlib.loads(prefs.read_bytes()), {"iUWPGroupTest": "after-close", "other": 42})

    def test_private_group(self):
        base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        app = base / "Groups.app"
        app.mkdir()
        exe, obj = app / "Groups", base / "groups.o"
        info = plistlib.loads((SOURCE / "ControlProbe/Info.plist").read_bytes())
        identifier = "org.iuwp.groups"
        info.update(CFBundleIdentifier=identifier, CFBundleExecutable=exe.name)
        (app / "Info.plist").write_bytes(plistlib.dumps(info))
        subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-isystem", ZIG.parent / "lib/include",
                        "-fno-stack-protector", "-O2", "-c", ROOT / "tests/guest/groups.m", "-o", obj], check=True)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, obj, BUILD / "submit.o",
                        *(ROOT / "tests/system" / (name + ".tbd") for name in ("libSystem", "objc", "Foundation", "CoreFoundation"))],
                       check=True)
        runtime = self.runtime(base, app)

        def launch(home, mode, group=None):
            options = ["--guest-env", "IUWP_PRIVATE_APP_GROUP=" + group] if group else []
            result = subprocess.run([args.host, "--sysroot", args.sysroot, "--home", home,
                                     "--uikit-runtime", runtime, "--bundle-id", identifier,
                                     "--guest-env", "GROUP_TEST=" + mode, *options, "--display", "320x480",
                                     "--frame", base / "frame.bmp", exe], timeout=90, capture_output=True)
            self.assertEqual(result.returncode, 0, (mode, result.stderr[-1200:]))

        (base / "first").mkdir()
        (base / "second").mkdir()
        first, second = (launcher.prepare_data(base / name) for name in ("first", "second"))
        group = "group.app.ish.iSH"
        relative = Path("Library/SharedResources/AppGroups") / group / "probe.txt"
        launch(first, "A", group)
        launch(first, "r", group)
        launch(second, "n")
        launch(second, "n", "group.app.ish.iSH/../other")
        self.assertFalse((second / relative.parent).exists())
        launch(second, "B", group)
        self.assertEqual((first / relative).read_bytes(), b"A")
        self.assertEqual((second / relative).read_bytes(), b"B")
        for home, expected in ((first, "A"), (second, "B")):
            path = home / "Library/Preferences" / (group + ".plist")
            self.assertEqual(plistlib.loads(path.read_bytes())["iUWPGroupTest"], expected)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--bridge", type=Path)
    args, rest = parser.parse_known_args()
    unittest.main(argv=[__file__, *rest])
