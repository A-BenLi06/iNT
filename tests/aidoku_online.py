"""Read a network chapter with a local Aidoku v0.9-4 IPA and a loopback-only source."""
import argparse
from contextlib import closing
import hashlib
import io
from pathlib import Path
import plistlib
import sqlite3
import subprocess
import sys
import unittest
import zipfile

from PIL import Image

from aidoku import InstalledAidoku
from aidoku_server import PAGES, Server
from ipa import BUILD, HOST


class Online(InstalledAidoku):
    browse = ["--tap", "0.30,0.966"]
    add = ["--tap", "0.928,0.026"]
    read = ["--tap", "0.33,0.18", "--wait-frames", "2",
            "--tap", "0.25,0.345", "--wait-frames", "3",
            "--tap", "0.48,0.309", "--wait-frames", "5"]

    def setUp(self):
        self.cli, self.identifier, self.home = self.install(args.ipa)
        self.library = self.home / "data/Library"

    def capture(self, stage, actions, options=()):
        frame = self.work / f"{stage}.bmp"
        result = subprocess.run([*self.cli, "run", "--host", args.host, "--auto-uikit",
                                 "--sysroot", args.sysroot, "--network", "loopback", "--trace",
                                 "--display", "390x844", "--instruction-limit", "50000000000",
                                 "--timeout-ms", "650000", "--frame", frame, *actions,
                                 self.identifier, *options], capture_output=True, timeout=690)
        self.assertEqual(result.returncode, 0, result.stderr[-1300:])
        with Image.open(frame) as raw:
            self.assertEqual(raw.size, (390, 844))
            image = raw.convert("RGB")
        image.save(BUILD / f"aidoku-check-{stage}.png")
        self.stores(self.home)
        return image

    def check_source(self, identifier):
        path = self.library / "Application Support/Local.sqlite"
        with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
            rows = db.execute("SELECT ZID FROM ZSOURCE").fetchall()
        self.assertEqual(rows, [(identifier,)])

    def check_cache(self, origin, pages):
        # This release uses Nuke's default SHA-1 URL keys for raw image data.
        cache = self.library / "Caches" / (self.identifier + ".datacache")
        for path, data in pages.items():
            key = hashlib.sha1((origin + path).encode()).hexdigest()
            self.assertTrue((cache / key).read_bytes() == data, path)

    def test_suwayomi(self):
        pages = self.make_pages(args.host, args.sysroot, [[], ["views"], ["text"]])
        for path, data in zip(PAGES, pages, strict=True):
            (self.work / path[1:]).write_bytes(data)
        with Server(self.work, verbose=args.verbose_http) as source:
            # Use the app's own setup form, including its server check.
            image = self.capture("suwayomi", [
                *self.browse, *self.add, "--tap", "0.834,0.572", "--tap", "0.23,0.668",
                "--type-text", source.url, "--tap", "0.872,0.081", "--wait-frames", "2",
                *self.read], ["-General.incognitoMode", "NO"])
        self.assertEqual(source.failures, [])
        self.check_source("suwayomi.suwayomi")
        prefs = self.library / "Preferences" / (self.identifier + ".plist")
        self.assertEqual(plistlib.loads(prefs.read_bytes())["suwayomi.suwayomi.server"], source.url)
        for event in ("/", "AUTH_MODE", "SearchManga", "/cover.png", "GetMangaUpdate", "GetPages", *PAGES):
            self.assertIn(event, source.events)
        self.check_cache(source.url, dict(zip(PAGES, pages, strict=True)))
        self.check_page(image, pages[0])

    def test_plugin(self):
        if not args.plugin:
            self.skipTest("prepare tests/aidoku_plugin and pass --plugin")
        from aidoku_plugin import NAME, serve

        with serve(verbose=args.verbose_http) as source:
            options = ["-Browse.sourceLists", f'("{source.url}")', "-Browse.languages", '("en")']
            self.capture("plugin-install", [*self.browse, *self.add, "--tap", "0.834,0.732",
                                            "--wait-frames", "3"], options)
            package = f"/sources/{NAME}.aix"
            self.assertIn(package, source.events)
            self.check_source("en.iuwp")
            module = self.library / "Application Support/Sources/en.iuwp/main.wasm"
            with zipfile.ZipFile(io.BytesIO(source.files[package])) as archive:
                self.assertTrue(module.read_bytes() == archive.read("Payload/main.wasm"))
            # Reopen the same installation. Dismiss an interrupted refresh
            # only if the app recorded one on the previous launch.
            prefs = self.library / "Preferences" / (self.identifier + ".plist")
            interrupted = prefs.exists() and plistlib.loads(prefs.read_bytes()).get("Flag.libraryRefreshInProgress")
            cancel = ["--tap", "0.5,0.594"] if interrupted else []
            image = self.capture("plugin-reader", [*self.browse, *cancel, *self.read], options)
        for path in ("/index.min.json", "/catalog", "/details", "/pages", "/1.png", "/2.png"):
            self.assertIn(path, source.events)
        self.check_cache(source.url.rsplit("/", 1)[0], {p: source.files[p] for p in ("/1.png", "/2.png")})
        self.check_page(image, source.files["/1.png"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--verbose-http", action="store_true")
    parser.add_argument("--plugin", action="store_true", help="also compile and install the local WebAssembly source")
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
