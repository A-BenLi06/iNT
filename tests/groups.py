"""Opt-in NSFileManager private-group bridge on a local iOS system root."""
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
                        *(ROOT / "tests/system" / (name + ".tbd") for name in ("libSystem", "objc", "Foundation"))],
                       check=True)
        runtime = base / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(app, runtime)
        if args.bridge:
            shutil.copyfile(args.bridge, runtime / "iUWPUIKit.dylib")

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


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--bridge", type=Path)
    args, rest = parser.parse_known_args()
    unittest.main(argv=[__file__, *rest])
