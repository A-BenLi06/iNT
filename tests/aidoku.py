"""Optional end-to-end check using the upstream Aidoku v0.9-4 IPA supplied locally."""
import argparse
from contextlib import closing
import hashlib
import io
from pathlib import Path
import plistlib
import sqlite3
import subprocess
import sys
import tempfile
import unittest
import zipfile

from PIL import Image, ImageChops, ImageStat
from ipa import BUILD, HOST, ROOT, launcher


class InstalledAidoku(unittest.TestCase):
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

    def install(self, ipa):
        # This is an opt-in check for a particular public release. Never use
        # the user's desktop library or package the app in the test kit.
        with ipa.open("rb") as source:
            digest = hashlib.file_digest(source, "sha256").hexdigest()
        self.assertEqual(digest, "473e28cda194e57434f2a9e3ad26abbc8f9c18784047eb0e931a51b47df8970c",
                         "expected Aidoku v0.9-4")
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        library = self.work / "apps"
        cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
        install = subprocess.run([*cli, "install", ipa], capture_output=True, timeout=60)
        self.assertEqual(install.returncode, 0, install.stderr)
        identifier = install.stdout.decode().strip()
        home = launcher.location(library, identifier)
        return cli, identifier, home

    def make_pages(self, host, sysroot, scenes):
        pages = []
        for scene in scenes:
            result = subprocess.run([host, "--sysroot", sysroot, "--display", "390x844@3",
                                     "--timeout-ms", "60000", BUILD / "offscreen", *scene],
                                    capture_output=True, timeout=70)
            self.assertEqual(result.returncode, 0, result.stderr[-1000:])
            pages.append(result.stdout)
        self.assertEqual(len(set(pages)), len(scenes))
        return pages

    def check_page(self, image, page):
        # Both test books are fitted to the screen width and centered.
        # Allow minor differences between CoreGraphics and Pillow filtering.
        with Image.open(io.BytesIO(page)) as raw:
            height = round(image.width * raw.height / raw.width)
            top = (image.height - height) // 2
            region = image.crop((0, top, image.width, top + height))
            expected = raw.convert("RGB").resize(region.size, Image.Resampling.BILINEAR)
        error = ImageStat.Stat(ImageChops.difference(expected, region)).mean
        self.assertLess(max(error), 3, error)


class Aidoku(InstalledAidoku):
    @staticmethod
    def pink_pixels(image, box):
        region = image.crop(box)
        colors = region.getcolors(region.width * region.height)
        return sum(n for n, (r, g, b) in colors if r > 190 and r - g > 80)

    def check_tab(self, image, tab, stage):
        # Only the selected tab's caption uses the app's pink tint.
        # All five icons can be tinted, so exclude the icons.
        selected = [i for i in range(5)
                    if self.pink_pixels(image, (78 * i, 831, 78 * (i + 1), 844)) >= 20]
        self.assertEqual(selected, [tab], stage)

    def check_incognito(self, image, stage, enabled=True):
        # Incognito Mode adds a banner at startup. Include both positions
        # of the switch, before and after restarting the app.
        switch = image.crop((305, 164, 356, 225))
        green = sum(n for n, (r, g, b) in switch.getcolors(51 * 61)
                    if g > 145 and g - r > 65 and g - b > 30)
        if enabled:
            self.assertGreater(green, 300, stage)
        else:
            self.assertLess(green, 30, stage)
        # The Downloads row scrolls underneath the bar. A missing
        # backdrop makes its blue icon and black text overlap the tabs.
        icons = image.crop((0, 796, 390, 829))
        colors = icons.getcolors(icons.width * icons.height)
        self.assertLess(sum(n for n, (r, g, b) in colors if b - r > 110 and b - g > 20), 20, stage)
        self.assertLess(sum(icons.convert("L").histogram()[:80]), 20, stage)
        for i in range(5):
            self.assertGreater(self.pink_pixels(icons, (78 * i, 0, 78 * (i + 1), icons.height)), 80,
                               (stage, i))

    def test_launch_and_switch_tabs(self):
        cli, identifier, home = self.install(args.ipa)
        _, bundle = launcher.installation(home, identifier)
        frames = {}
        prefs = {}
        for stage, tab in (("library", 0), ("toggle", 3), ("settings", 3)):
            frame = self.work / (stage + ".bmp")
            action = ["--tap", "0.70,0.966"] if tab == 3 else []
            # Ending a capture can interrupt the app's automatic refresh.
            # Dismiss its recovery alert with Cancel using the UI. Leave the
            # plist untouched and do not change the setting on relaunch.
            if prefs.get("Flag.libraryRefreshInProgress"):
                action.extend(["--tap", "0.5,0.594"])
            if stage == "toggle":
                # The switch can turn green before Foundation writes the
                # existing preferences domain. Keep the guest loop running.
                action.extend(["--tap", "0.875,0.214", "--wait-frames", "1"])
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
            self.check_tab(image, tab, stage)
            frames[stage] = image
            stores = self.stores(home)
            plist = home / "data/Library/Preferences" / (identifier + ".plist")
            prefs = plistlib.loads(plist.read_bytes()) if plist.is_file() else {}
            self.assertIs(prefs.get("General.incognitoMode", False), stage != "library", stage)
            if stage == "library":
                initial = stores
            else:
                self.assertEqual(stores, initial)
                self.check_incognito(image, stage)
        changed = ImageChops.difference(frames["library"], frames["settings"]).crop((0, 145, 390, 794)).convert("L")
        self.assertGreater(sum(changed.histogram()[24:]), 1500, "tab body did not change")
        with zipfile.ZipFile(args.ipa) as source:
            for relative in ("Info.plist", "Aidoku", "Frameworks/AsyncDisplayKit.framework/AsyncDisplayKit"):
                self.assertTrue((bundle / relative).read_bytes() == source.read("Payload/Aidoku.app/" + relative),
                                relative)

    def test_local_cbz(self):
        self.check_local_cbz(swipe=False)

    def test_swipe_cbz(self):
        self.check_local_cbz(swipe=True)

    def test_close_window_cbz(self):
        self.check_local_cbz(swipe=True, close_window=True)

    def window(self, identifier, home):
        from lifecycle import desktop_window
        record, bundle = launcher.installation(home, identifier)
        runtime = Path(tempfile.mkdtemp(dir=self.work, prefix="Runtime-"))
        launcher.stage_uikit(bundle, runtime)
        command = [args.host.resolve(), "--window", "--trace", "--bundle-id", identifier,
                   "--display", "390x844", "--sysroot", args.sysroot, "--home", launcher.prepare_data(home),
                   "--uikit-runtime", runtime, bundle / record["executable"]]
        return desktop_window(command, self.work)

    @staticmethod
    def window_click(app, x, y):
        app.click(x, y)
        app.marker(b"pointer up")
        for _ in range(2):
            app.marker(b"idle frame submitted after input")
        return app.client_image().resize((390, 844))

    def test_window_settings(self):
        _, identifier, home = self.install(args.ipa)
        plist = home / "data/Library/Preferences" / (identifier + ".plist")
        prefs = {}
        for stage in ("first launch", "relaunch"):
            with self.window(identifier, home) as app:
                app.marker(b"frame submitted")
                settings = self.window_click(app, .70, .966)
                if prefs.get("Flag.libraryRefreshInProgress"):
                    settings = self.window_click(app, .5, .594)
                self.check_tab(settings, 3, stage)
                if stage == "first launch":
                    self.check_incognito(settings, stage, enabled=False)
                    settings = self.window_click(app, .875, .214)
                else:
                    settings.save(BUILD / "aidoku-check-window-settings.png")
                self.check_incognito(settings, stage)
                app.close()
                app.marker(b"background")
                app.marker(b"terminate")
            prefs = plistlib.loads(plist.read_bytes())
            self.assertIs(prefs.get("General.incognitoMode"), True, stage)
            stores = self.stores(home)
            if stage == "first launch":
                initial = stores
            else:
                self.assertEqual(stores, initial)

    def test_window_source_sheet(self):
        _, identifier, home = self.install(args.ipa)
        with self.window(identifier, home) as app:
            app.marker(b"frame submitted")

            browse = self.window_click(app, .30, .966)
            self.check_tab(browse, 1, "Browse")
            sheet = self.window_click(app, .928, .026)
            sheet.save(BUILD / "aidoku-check-add-source.png")
            # Verify the Import Source button and the four built-in GET
            # buttons. Do not actually install a source in this test.
            self.assertGreater(self.pink_pixels(sheet, (120, 106, 270, 143)), 150)
            for y in (249, 327, 405, 483):
                self.assertGreater(self.pink_pixels(sheet, (298, y - 12, 351, y + 12)), 40, y)
            restored = self.window_click(app, .072, .082)
            self.assertIsNone(ImageChops.difference(browse, restored).getbbox())
            self.check_tab(self.window_click(app, .70, .966), 3, "Settings after dismissal")
            app.close()
        self.stores(home)

    def close_reader_window(self, identifier, home, steps):
        # Use the real Windows client area, window close and guest run loop.
        # Do not dismiss the reader, write the app's DB or synthesize UIKit events.
        with self.window(identifier, home) as app:
            app.marker(b"frame submitted")
            for action, value in zip(steps[::2], steps[1::2], strict=True):
                if action == "--wait-frames":
                    for _ in range(int(value)):
                        app.marker(b"idle frame submitted")
                else:
                    self.assertEqual(action, "--tap")
                    app.click(*map(float, value.split(",")))
                    app.marker(b"frame submitted")
            app.drag((0.17, 0.52), (0.86, 0.52))
            app.marker(b"frame submitted")
            for _ in range(5):
                app.marker(b"idle frame submitted")
            app.close()
            app.marker(b"background")
            app.marker(b"terminate")

    def check_local_cbz(self, *, swipe, close_window=False):
        cli, identifier, home = self.install(args.ipa)
        data = home / "data"
        sample = data / "Documents/Local/Sample"
        sample.mkdir(parents=True)
        # Generate the pages in guest UIKit. The swipe must land in the
        # middle of a chapter, not rely on clamping at the end of a book.
        scenes = [[], ["views"]]
        if swipe:
            scenes.append(["text"])
        pages = self.make_pages(args.host, args.sysroot, scenes)
        (sample / "cover.png").write_bytes(pages[0])
        with zipfile.ZipFile(sample / "Chapter 1.cbz", "x", zipfile.ZIP_DEFLATED) as archive:
            for i, page in enumerate(pages, 1):
                archive.writestr(f"{i:03}.png", page)

        def capture(stage, actions, options=()):
            frame = self.work / (stage + ".bmp")
            result = subprocess.run([*cli, "run", "--host", args.host, "--auto-uikit",
                                     "--sysroot", args.sysroot, "--display", "390x844",
                                     "--instruction-limit", "30000000000", "--timeout-ms", "720000",
                                     "--frame", frame, *actions, identifier, *options],
                                    capture_output=True, timeout=740)
            self.assertEqual(result.returncode, 0, result.stderr[-1000:])
            with Image.open(frame) as raw:
                self.assertEqual(raw.size, (390, 844))
                image = raw.convert("RGB")
            image.save(BUILD / f"aidoku-check-{stage}.png")
            return image

        # Browse, Add Source, GET Local Files, Done. Let the sheet dismiss
        # before closing the process. Do not write the app's databases.
        browse = ["--tap", "0.30,0.966"]
        prefix = "window-" if close_window else "swipe-" if swipe else ""
        capture(prefix + "sources",
                [*browse, "--tap", "0.928,0.026", "--tap", "0.834,0.295",
                 "--tap", "0.9,0.08", "--wait-frames", "2"])
        original = self.stores(home)
        support = data / "Library/Application Support"
        with closing(sqlite3.connect((support / "Local.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
            self.assertEqual(db.execute("SELECT ZID FROM ZSOURCE WHERE ZID='local'").fetchall(), [("local",)])
        prefs = data / "Library/Preferences" / (identifier + ".plist")

        def open_chapter():
            # Each capture ends a different process. Check for the app's
            # recovery alert again before each launch, including resume.
            interrupted = prefs.exists() and plistlib.loads(prefs.read_bytes()).get("Flag.libraryRefreshInProgress")
            cancel = ["--tap", "0.5,0.594"] if interrupted else []
            return [*browse, *cancel, "--tap", "0.33,0.18", "--wait-frames", "2",
                    "--tap", "0.25,0.345", "--wait-frames", "3",
                    "--tap", "0.48,0.309", "--wait-frames", "5"]

        if close_window:
            self.close_reader_window(identifier, home, open_chapter())
        elif swipe:
            # Use default gestures, close the reader with its own button,
            # then reopen the book without supplying a page or swiping.
            capture("swipe-closed", [*open_chapter(), "--swipe", "0.17,0.52,0.86,0.52",
                                     "--wait-frames", "5", "--tap", "0.072,0.027", "--wait-frames", "4"])
        else:
            image = capture("page2", [*open_chapter(), "--tap", "0.14,0.52", "--wait-frames", "2"],
                            ["-Reader.readingMode", "rtl", "-Reader.tapZones", "left-right",
                             "-Reader.disableDoubleTap", "YES", "-Reader.animatePageTransitions", "NO",
                             "-General.incognitoMode", "NO"])
        self.assertEqual(self.stores(home), original)
        with closing(sqlite3.connect((support / "Aidoku.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
            rows = db.execute("""
                SELECT h.ZCOMPLETED, h.ZDATEREAD, h.ZPROGRESS FROM ZHISTORY h JOIN ZCHAPTER c
                ON c.ZID=h.ZCHAPTERID AND c.ZMANGAID=h.ZMANGAID AND c.ZSOURCEID=h.ZSOURCEID
                WHERE h.ZSOURCEID='local' AND h.ZMANGAID='Sample' AND c.ZTITLE='Chapter 1'
            """).fetchall()
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0][0], 0 if swipe else 1)
            self.assertIsNotNone(rows[0][1])
            if swipe:
                self.assertEqual(rows[0][2], 2)
        if swipe:
            image = capture(prefix + "resumed", open_chapter())
            self.assertEqual(self.stores(home), original)
        cached = (data / "Library/Caches/ReaderSessions").glob("*/*.png")
        self.assertCountEqual([path.read_bytes() for path in cached], pages)
        self.check_page(image, pages[1])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
