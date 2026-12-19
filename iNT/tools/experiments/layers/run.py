"""Run UIKit on the translated host, streaming retained subtrees to a Windows GPU process."""
import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
from time import perf_counter

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "tests"))
from bridge import build_library, ZIG

OUT = ROOT / "build/arch-layers"
SERVER = OUT / "server.exe"
FRAME = 390 * 844 * 4
COUNT = 25


def build():
    stubs = ("libSystem", "objc", "Foundation", "UIKit", "CoreGraphics", "QuartzCore")
    build_library("guest", [HERE / "guest.m"], [f"tests/system/{name}.tbd" for name in stubs],
                  executable=True, output_directory=OUT)
    subprocess.run([ZIG / "zig.exe", "c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-municode",
                    HERE / "server.cpp", "-ld3d11", "-ld2d1", "-o", SERVER], check=True)


def measure(args, mode):
    command = [args.host, "--timeout-ms", "120000", "--instruction-limit", "8000000000",
               "--display", "390x844", "--sysroot", args.sysroot, OUT / "guest", mode]
    output = OUT / f"{mode}.bgra"
    start = perf_counter()
    if mode == "oracle":
        with output.open("wb") as stream:
            guest = subprocess.run(command, stdout=stream, stderr=subprocess.PIPE, timeout=130, check=True)
        uploaded = FRAME * COUNT
        wire = uploaded
    else:
        with subprocess.Popen([SERVER, "-", output], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as gpu:
            try:
                guest = subprocess.run(command, stdout=gpu.stdin, stderr=subprocess.PIPE, timeout=130, check=True)
                reply, _ = gpu.communicate(timeout=30)
            finally:
                if gpu.poll() is None:
                    gpu.kill()
            match = re.fullmatch(rb"frames=25 geometryOnly=(\d+) upload=(\d+)\s*", reply)
            if gpu.returncode or not match or int(match[1]) != (23 if mode == "retained" else 0):
                raise RuntimeError(f"unexpected server output {reply!r}")
            uploaded = int(match[2])
            wire = uploaded + COUNT * (20 + 4 + (2 if mode == "retained" else 1) * 100)
    wall = perf_counter() - start
    timing = re.search(rb"LayerTrial renders=(\d+) us=(\d+) raster_us=(\d+)", guest.stderr)
    if not timing or int(timing[1]) != (3 if mode == "retained" else COUNT) or output.stat().st_size != COUNT * FRAME:
        raise RuntimeError(f"invalid guest run {guest.stderr[-500:]!r}")
    pixels = output.read_bytes()
    if len({hashlib.sha256(pixels[i:i + FRAME]).digest() for i in range(0, len(pixels), FRAME)}) != COUNT:
        raise AssertionError("expected distinct frames including a mid-pan subtree update")
    result = dict(mode=mode, renders=int(timing[1]), guest_loop_ms=int(timing[2])/1e3,
                  raster_ms=int(timing[3])/1e3, pixel_bytes=uploaded,
                  launch_to_exit_ms=round(1000 * wall, 3), wire_bytes=wire,
                  bgra_sha256=hashlib.sha256(pixels).hexdigest())
    print(result, flush=True)
    return result


def reject_invalid():
    # Exercise the real stream decoder, including missing texture generations.
    import struct
    header = struct.pack("<6I", 390, 844, 2, 0, 1, 0)
    draw = struct.pack("<2I23f", 2, 1, 0, 0, 390, 844, 0, 0, 390, 844, *([0]*6), 1, 1, *([0]*4), 1, 0, 0)
    for packet in [header[:-1], header + draw*2, header[:16] + struct.pack("<I", 2)]:
        test = subprocess.run([SERVER, "-", OUT / "invalid.bgra"], input=packet, capture_output=True, timeout=15)
        if test.returncode != 1 or b"80070057" not in test.stderr:
            raise AssertionError(test.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / "build/iuwp.exe")
    parser.add_argument("--sysroot", type=Path, default=ROOT / ".cache/sysroot")
    args = parser.parse_args()
    build()
    runs = [measure(args, mode) for mode in ("oracle", "full", "retained", "retained", "full")]
    if len({r["bgra_sha256"] for r in runs}) != 1:
        raise AssertionError("guest root raster and GPU replay differ")
    reject_invalid()
    medians = {mode: {key: median(r[key] for r in runs if r["mode"] == mode)
                      for key in ("raster_ms", "guest_loop_ms", "launch_to_exit_ms")} for mode in ("full", "retained")}
    report = dict(timestamp=datetime.now().astimezone().isoformat(), frames=COUNT, matched=True,
                  host_sha256=hashlib.sha256(args.host.read_bytes()).hexdigest(),
                  invalid_rejected=3, runs=runs, medians=medians)
    (OUT / "verification.json").write_text(json.dumps(report, indent=2))
    print(medians)
