"""Build pinned ioswine NetProbe offline. Use --live to run its public HTTPS GET."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile

import trust_assets

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

REVISION = "6abc931e37d9c687ef03eb7d73f2ecf081ef236a"
URL = "https://jsonplaceholder.typicode.com/todos/1"


def build(repo, work):
    """Read only local objects, including when the checkout is a partial clone."""
    app = work / "NetProbe.app"
    app.mkdir()
    for path in ("apps/NetProbe/main.m", "apps/NetProbe/FixtureAPI.h", "apps/NetProbe/Foundation.tbd",
                 "apps/NetProbe/Info.plist", "apps/TapLamp/libobjc.tbd", "apps/TapLamp/CoreFoundation.tbd",
                 "libsys/libSystem.tbd"):
        data = subprocess.check_output(["git", "-C", repo, "--no-lazy-fetch", "show", f"{REVISION}:tests/{path}"])
        dest = app if path.endswith("Info.plist") else work
        (dest / Path(path).name).write_bytes(data)

    zig = ROOT / ".venv/Lib/site-packages/ziglang"
    subprocess.run([zig / "zig.exe", "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding",
                    "-nostdlib", "-fno-stack-protector", "-fblocks", "-O2", "-isystem", zig / "lib/include",
                    "-fobjc-arc", "-c", "main.m", "-o", "probe.o"], cwd=work, check=True)
    # tests/ld64.py may download the linker. Require a preinstalled copy here.
    lld = shutil.which("ld64.lld")
    link = [lld] if lld else [ROOT / ".cache/rust-lld.exe", "-flavor", "darwin"]
    program = app / "NetProbe"
    subprocess.run([*link, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0", "-fixup_chains",
                    "-e", "_main", "-o", program, "probe.o", "Foundation.tbd", "libobjc.tbd",
                    "CoreFoundation.tbd", "libSystem.tbd"], cwd=work, check=True)
    return program


class PublicHTTPS(unittest.TestCase):
    def test_netprobe(self):
        root = options.sysroot.resolve()
        trust_assets.check_launch(root)
        bundle = root / "System/Library/Security/Certificates.bundle"
        trust_assets.check_anchors(bundle, trust_assets.check_bundle(bundle))
        with TemporaryDirectory(prefix="iuwp-public-") as directory:
            work = Path(directory)
            program = build(options.ioswine, work)
            # Exercise the same IPA import and launch paths as the desktop library.
            package = work / "NetProbe.ipa"
            with ZipFile(package, "x") as archive:
                for file in (program, program.parent / "Info.plist"):
                    archive.write(file, "Payload/NetProbe.app/" + file.name)
            cli = [sys.executable, "-B", ROOT / "tools/ipa.py", "--library", work / "apps"]
            install = subprocess.run([*cli, "install", package], cwd=work, capture_output=True, timeout=20)
            self.assertEqual(install.returncode, 0, install.stderr[-1200:])
            if not options.live:
                self.skipTest("offline preflight passed, pass --live to run urlsession-public")
            command = [*cli, "run", "--host", options.host.resolve(), "--network", "client",
                       "--sysroot", root, "--trace", "--timeout-ms", "55000",
                       "--instruction-limit", "1000000000", "--guest-env",
                       "IOSWINE_NET_FIXTURE_PROBE=urlsession-public", "--", "org.ioswine.fixture.netprobe"]
            run = subprocess.run(command, cwd=work, capture_output=True, timeout=80)
        output = run.stdout.decode(errors="replace").splitlines()
        trace = run.stderr.decode(errors="replace")
        self.assertEqual(run.returncode, 0, (output, trace[-1200:]))
        self.assertIn(f"NetProbe: urlsession GET {URL}", output)
        self.assertIn("NetProbe: http status=200 path=/todos/1", output)
        # Upstream checks both length and contents against a literal in main.m.
        self.assertIn("NetProbe: public HTTPS body OK (83 exact bytes)", output)
        self.assertEqual(trace.count(" trustd listener="), 1)
        self.assertNotIn(" trust=", trace)  # Host verifier fallback.
        for path in ("/usr/libexec/trustd", "/System/Library/Security/Certificates.bundle/Anchors.plist"):
            opened = re.search(r"open\[5\] [^\n]* path=" + re.escape(path) + r" -> [0-9a-f]+\b", trace)
            self.assertIsNotNone(opened, f"no successful open of {path}")
        self.assertRegex(trace, r"guarded_open_np\[441\] [^\n]* path=/private/var/protected/trustd/"
                                r"valid\.sqlite3 -> [0-9a-f]+\b")
        # Other Security.framework messages can share the channel. Match the
        # decoded certificate requests to the daemon's validated Mach replies.
        requests = re.findall(r" trustd op8 decode=6 certs=([1-9]\d*)\b", trace)
        verdicts = re.findall(r" trustd reply id=20000000 bits=12 size=\d+ verdict=(-?\d+)", trace)
        self.assertGreaterEqual(len(requests), 2, "expected the same daemon to serve repeated requests")
        self.assertEqual(verdicts, ["4"] * len(requests))
        self.assertEqual(trace.count(" trustd reply "), len(verdicts))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--live", action="store_true", help=f"run the guest GET to {URL}")
    options, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
