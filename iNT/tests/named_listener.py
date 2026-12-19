"""Build the original ioswine NSXPCListener fixture offline and verify its echo."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

from ioswine_probe import ROOT, build

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

NAME = "NamedListenerProbe"
SERVICE = "org.ioswine.test.named-listener"


class NamedListener(unittest.TestCase):
    def test_echo(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-named-app-") as folder:
            program = build(options.ioswine, Path(folder), NAME)
            run = subprocess.run([options.host, "--sysroot", options.sysroot, "--network", "off",
                                  "--timeout-ms", "45000", "--instruction-limit", "1000000000", program],
                                 capture_output=True, timeout=55)
        self.assertEqual(run.returncode, 0, (run.stdout, run.stderr[-1500:]))
        lines = run.stdout.decode().splitlines()
        prefix = NAME + ": "
        self.assertEqual(lines[:3], [prefix + "start service=" + SERVICE, prefix + "listener resume",
                                     prefix + "client resume"])
        # The delegate may run before the client's send log or just after it.
        self.assertEqual(len(lines), 8, lines)
        self.assertIn(prefix + "listener:shouldAcceptNewConnection:", lines[3:5])
        sent = [re.fullmatch(r"NamedListenerProbe: client sends nonce=([0-9]+)", s) for s in lines[3:5]]
        match = next((m for m in sent if m), None)
        self.assertIsNotNone(match, lines)
        nonce = match.group(1)
        self.assertEqual(lines[5:], [prefix + "server received nonce=" + nonce,
                                     prefix + "client reply nonce=" + nonce,
                                     prefix + "PASS code=0 accepted=1 handled=1"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path, nargs="?")
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--build-only", action="store_true", help="leave the app in build/ without running it")
    options, rest = parser.parse_known_args()
    if options.build_only:
        print(build(options.ioswine, ROOT / "build", NAME))
    elif options.sysroot is None:
        parser.error("supply a local iOS system directory or use --build-only")
    else:
        unittest.main(argv=[sys.argv[0], *rest])
