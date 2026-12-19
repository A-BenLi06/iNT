"""Test explicit pasteboard transfer with the frame runner's private clipboard."""
import argparse
from contextlib import nullcontext
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from PIL import Image

from firmware import build_scene_probe
from ipa import BUILD, HOST, launcher


class Board(unittest.TestCase):
    def setUp(self):
        folder = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="iuwp-board-"))).resolve()
        self.program, identifier = build_scene_probe(folder, "board")
        runtime = folder / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(self.program.parent, runtime)
        if not options.isolated:
            shutil.copy(BUILD / "Runtime/iUWPPasteboard.dylib", runtime)
        self.frame = folder / "board.bmp"
        self.runner = [options.host.resolve(), "--network", "off", "--sysroot", options.sysroot.resolve(),
                       "--home", launcher.prepare_data(folder), "--uikit-runtime", runtime,
                       "--bundle-id", identifier, "--display", "360x480", "--frame", self.frame,
                       "--instruction-limit", "2400000000", "--timeout-ms", "150000"]

    def test_requires_opt_in(self):
        for key in ("export-pasteboard", "import-pasteboard"):
            with self.subTest(key=key):
                run = subprocess.run([*self.runner, "--key", key, self.program], capture_output=True, timeout=10)
                self.assertEqual(run.returncode, 125, run.stderr)
                self.assertIn(b"--local-pasteboard", run.stderr)
                self.assertFalse(self.frame.exists())

    def test_round_trip(self):
        tap = ["--tap", "0.5,0.5"]
        for restore in (True, False):
            with self.subTest(restore=restore):
                # The app overwrites the board with a different value after export.
                # Without import, its last tap must still see the replacement.
                read = ["--key", "import-pasteboard"] if restore else []
                self.frame.unlink(missing_ok=True)
                flag = "--isolated-pasteboard" if options.isolated else "--local-pasteboard"
                session = launcher.pasteboard_session(options.sysroot.resolve(), False) if options.isolated else nullcontext()
                with session as env:
                    run = subprocess.run([*self.runner, flag, *tap, "--key", "export-pasteboard",
                                          *tap, *read, *tap, self.program], env=env, capture_output=True, timeout=170)
                self.assertEqual(run.returncode, 0, (run.stdout, run.stderr[-1000:]))
                self.assertEqual(run.stdout.splitlines(), [
                    b"BoardProbe: step=0 exact=1 advanced=1",
                    b"BoardProbe: step=1 exact=1 advanced=1",
                    b"BoardProbe: step=2 exact=1 advanced=1" if restore else b"BoardProbe: step=2 exact=0 advanced=0"])
                with Image.open(self.frame, formats=["BMP"]) as image:
                    self.assertEqual(image.size, (360, 480))
                    self.assertEqual(image.getpixel((50, 100)), (0, 255, 0) if restore else (0, 0, 0))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--isolated", action="store_true", help="exercise a private WSM pasteboard service")
    parser.add_argument("--host", type=Path, default=HOST)
    options, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
