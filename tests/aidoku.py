"""Optional end-to-end check using the upstream Aidoku v0.9-4 IPA supplied locally."""
import argparse
from contextlib import closing
import hashlib
from pathlib import Path
import plistlib
import sqlite3
import subprocess
import sys
import tempfile
import unittest
import zipfile

from PIL import Image, ImageChops
from ipa import BUILD, HOST, ROOT, launcher


class Aidoku(unittest.TestCase):
    def stores(self, home):
        identities = {}
        for name in ("Aidoku.sqlite", "Local.sqlite"):
            path = home / "data/Library/Application Support" / name
            self.assertTrue(path.is_file(), name)
            with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
                self.assertEqual(db.execute("PRAGMA quick_check").fetchall(), [("ok",)])
                self.assertEqual(db.execute("PRAGMA journal_mode").fetchone(), ("wal",))
                rows = db.execute("SELECT Z_UUID FROM Z_METADATA").fetchall()
                self.assertEqual(len(rows), 1)
                self.assertTrue(rows[0][0])
                identities[name] = rows[0][0]
        return identities

    def test_launch_and_switch_tabs(self):
        # This is an opt-in check for a particular public release. Never use
        # the user's desktop library or package the app in the test kit.
        with args.ipa.open("rb") as source:
            digest = hashlib.file_digest(source, "sha256").hexdigest()
        self.assertEqual(digest, "473e28cda194e57434f2a9e3ad26abbc8f9c18784047eb0e931a51b47df8970c",
                         "expected Aidoku v0.9-4")
        library = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve() / "apps"
        cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
        install = subprocess.run([*cli, "install", args.ipa], capture_output=True, timeout=60)
        self.assertEqual(install.returncode, 0, install.stderr)
        identifier = install.stdout.decode().strip()
        home = launcher.location(library, identifier)
        _, bundle = launcher.installation(home, identifier)
        frames = {}
        prefs = {}
        for stage, tab in (("library", 0), ("toggle", 3), ("settings", 3)):
            frame = library.parent / (stage + ".bmp")
            action = ["--tap", "0.70,0.966"] if tab == 3 else []
            # Ending a capture can interrupt the app's automatic refresh.
            # Dismiss its recovery alert with Cancel using the UI. Leave the
            # plist untouched and do not change the setting on relaunch.
            if prefs.get("Flag.libraryRefreshInProgress"):
                action.extend(["--tap", "0.5,0.594"])
            if stage == "toggle":
                action.extend(["--tap", "0.875,0.214"])
            result = subprocess.run([*cli, "run", "--host", args.host, "--auto-uikit",
                                     "--sysroot", args.sysroot, "--display", "390x844",
                                     "--instruction-limit", "6200000000", "--timeout-ms", "360000",
                                     "--frame", frame, *action, identifier], capture_output=True, timeout=390)
            self.assertEqual(result.returncode, 0, result.stderr[-1000:])
            self.assertNotIn(b"Failed to acquire RBSAssertion", result.stderr)
            with Image.open(frame) as raw:
                self.assertEqual(raw.size, (390, 844))
                image = raw.convert("RGB")
            image.save(BUILD / f"aidoku-check-{stage}.png")
            # Each screen has a title and a tab bar. Do not depend on
            # a localized title or on the exact text rasterizer.
            for region in ((0, 25, 390, 145), (0, 794, 390, 844)):
                low, high = image.crop(region).convert("L").getextrema()
                self.assertGreater(high - low, 60)
            # Only the selected tab's caption uses the app's pink tint.
            # All five icons can be tinted, so exclude the icons.
            selected = []
            for i in range(5):
                colors = image.crop((78 * i, 831, 78 * (i + 1), 844)).getcolors(78 * 13)
                if sum(n for n, (r, g, b) in colors if r > 190 and r - g > 80) >= 20:
                    selected.append(i)
            self.assertEqual(selected, [tab], stage)
            frames[stage] = image
            stores = self.stores(home)
            plist = home / "data/Library/Preferences" / (identifier + ".plist")
            prefs = plistlib.loads(plist.read_bytes()) if plist.is_file() else {}
            self.assertIs(prefs.get("General.incognitoMode", False), stage != "library", stage)
            if stage == "library":
                initial = stores
            else:
                self.assertEqual(stores, initial)
                # The switch must still be green in a fresh process
                # without another tap on the switch.
                # Incognito Mode also adds a banner above the navigation
                # bar at startup. Include both positions of the first row.
                switch = image.crop((305, 164, 356, 225))
                green = sum(n for n, (r, g, b) in switch.getcolors(51 * 61)
                            if g > 145 and g - r > 65 and g - b > 30)
                self.assertGreater(green, 300, stage)
        changed = ImageChops.difference(frames["library"], frames["settings"]).crop((0, 145, 390, 794)).convert("L")
        self.assertGreater(sum(changed.histogram()[24:]), 1500, "tab body did not change")
        with zipfile.ZipFile(args.ipa) as source:
            for relative in ("Info.plist", "Aidoku", "Frameworks/AsyncDisplayKit.framework/AsyncDisplayKit"):
                self.assertTrue((bundle / relative).read_bytes() == source.read("Payload/Aidoku.app/" + relative),
                                relative)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
