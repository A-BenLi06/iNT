"""Time clean Aidoku launches, optionally alternating two translated hosts."""
import argparse
import hashlib
from pathlib import Path
from statistics import median
import subprocess
import time
import unittest

from PIL import Image

from aidoku import InstalledAidoku
from ipa import HOST, launcher


class Benchmark(InstalledAidoku):
    def measure(self, host):
        _, identifier, home = self.install(args.ipa)
        record, bundle = launcher.installation(home, identifier)
        runtime = self.work / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(bundle, runtime)
        frame = self.work / "screen.bmp"
        command = [host, "--bundle-id", identifier, "--display", "390x844",
                   "--sysroot", args.sysroot, "--home", launcher.prepare_data(home),
                   "--uikit-runtime", runtime, "--timeout-ms", "360000",
                   "--instruction-limit", "16000000000", "--frame", frame]
        if args.tabs:
            for x in ("0.7", "0.3", "0.1"):
                command.extend(["--tap", x + ",0.966"])
        command.append(bundle / record["executable"])
        log = self.work / "output.log"
        with log.open("wb") as out:
            start = time.perf_counter()
            with subprocess.Popen(command, stdout=out, stderr=out) as child:
                try:
                    while child.poll() is None and not (frame.exists() and frame.stat().st_size):
                        if time.perf_counter() - start > 390:
                            self.fail("Timed out waiting for Aidoku")
                        time.sleep(.01)
                    first = time.perf_counter() - start
                    child.wait(timeout=max(1, 390 - first))
                finally:
                    if child.poll() is None:
                        child.kill()
            total = time.perf_counter() - start
        self.assertEqual(child.returncode, 0, log.read_bytes()[-1000:])
        with Image.open(frame) as image:
            self.assertEqual(image.size, (390, 844))
            rgb = image.convert("RGB")
            low, high = rgb.convert("L").getextrema()
            self.assertGreater(high - low, 60)
            digest = hashlib.sha256(rgb.tobytes()).hexdigest()
        print(f"{host.name} first={first:.3f}s total={total:.3f}s RGB={digest[:16]}", flush=True)
        return first, total, digest

    def test_first_frame(self):
        hosts = [args.host] if not args.compare else [args.compare, args.host]
        times = {host: [] for host in hosts}
        reference = None
        for n in range(args.repeat):
            for host in (reversed(hosts) if n % 2 else hosts):
                first, total, digest = self.measure(host)
                reference = reference or digest
                self.assertEqual(digest, reference, "Final RGB pixels changed")
                times[host].append((first, total))
        for host, runs in times.items():
            first, total = map(median, zip(*runs))
            print(f"{host} median first={first:.3f}s total={total:.3f}s (n={len(runs)})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--compare", type=Path)
    parser.add_argument("--tabs", action="store_true", help="Switch tabs three times after launch")
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    unittest.main(argv=[__file__])
