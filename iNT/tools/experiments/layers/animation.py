"""Measure a single DirectComposition animation in its own visible test window."""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
from datetime import datetime
import json
from pathlib import Path
from statistics import median
import subprocess
import sys
from time import perf_counter_ns, sleep

from run import HERE, OUT, ROOT, ZIG
from lifecycle import user, enum_proc


def find_window(pid):
    hwnd = None

    @enum_proc
    def visit(window, _):
        nonlocal hwnd
        owner, name = wt.DWORD(), ct.create_unicode_buffer(64)
        user.GetWindowThreadProcessId(window, ct.byref(owner))
        if owner.value == pid and user.GetClassNameW(window, name, 64) and name.value == "iUWP.Desktop":
            hwnd = window
            return False
        return True

    user.EnumWindows.argtypes = [enum_proc, wt.LPARAM]
    user.EnumWindows(visit, 0)
    if not hwnd:
        raise RuntimeError("test window missing")
    return hwnd


def prepare(args):
    animation, stream = OUT / "animation.exe", OUT / "retained.bin"
    subprocess.run([ZIG / "zig.exe", "c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-municode",
                    HERE / "animation.cpp", "-ld3d11", "-ldcomp", "-luser32", "-o", animation], check=True)
    # Reuse the two real guest textures. The producer has exited before
    # animation begins, so no intermediate geometry can come from UIKit.
    with stream.open("wb") as file:
        subprocess.run([args.host, "--timeout-ms", "120000", "--instruction-limit", "8000000000",
                        "--display", "390x844", "--sysroot", args.sysroot, OUT / "guest", "retained"],
                       stdout=file, check=True, timeout=130)
    return animation, stream


def measure(animation, stream, capture_tool):
    options = dict(stdout=subprocess.PIPE, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
    with subprocess.Popen([animation, stream], **options) as window:
        try:
            if window.stdout.readline().strip() != "ready":
                raise RuntimeError("animation initialization failed")
            hwnd = find_window(window.pid)
            sleep(.25)  # Let DWM attach the visible window before opening WGC.
            with subprocess.Popen([capture_tool, str(hwnd), str(window.pid), "2600"], **options) as capture:
                if capture.stdout.readline().strip() != "ready":
                    raise RuntimeError("capture initialization failed")
                sleep(.15)
                request = perf_counter_ns() // 1000
                if not user.PostMessageW(hwnd, 0x8001, 0, 0):
                    raise ct.WinError(ct.get_last_error())
                output, _ = capture.communicate(timeout=6)
                if capture.returncode:
                    raise RuntimeError(f"WGC exit {capture.returncode}")
            if not user.PostMessageW(hwnd, 0x10, 0, 0):
                raise ct.WinError(ct.get_last_error())
            commits, _ = window.communicate(timeout=5)
            if window.returncode:
                raise RuntimeError(f"animation exit {window.returncode}")
            commit = int(commits.strip())
        finally:
            if window.poll() is None:
                window.kill()
    records = [list(map(int, line.split())) for line in output.splitlines()]
    visible = [time for time, changed, _ in records if time >= request and changed]
    if (len(visible) < 2 or any(changed for time, changed, _ in records if time < request)
            or not records[-1][2] or not any(not initial for _, _, initial in records)):
        raise AssertionError("expected a stable initial frame, motion and exact central RGB restoration")
    gaps = [(b - a) / 1000 for a, b in zip(visible, visible[1:])]
    return dict(timestamp=datetime.now().astimezone().isoformat(), request_us=request, commit_us=commit,
                first_visible_ms=(visible[0] - request)/1000, changed_frames=len(visible),
                span_ms=(visible[-1] - visible[0])/1000, median_gap_ms=median(gaps), max_gap_ms=max(gaps),
                hz=(len(visible) - 1)*1e6/(visible[-1] - visible[0]), center_restored=True,
                samples=records)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=ROOT / "build/iuwp.exe")
    parser.add_argument("--sysroot", type=Path, default=ROOT / ".cache/sysroot")
    parser.add_argument("--capture", type=Path, default=ROOT / "build/arch-pan/capture.exe")
    parser.add_argument("--repeat", type=int, default=3)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    if not (OUT / "guest").is_file() or not args.capture.is_file():
        sys.exit("Run layers/run.py and capture/build.ps1 first")
    animation, stream = prepare(args)
    runs = []
    for _ in range(args.repeat):
        result = measure(animation, stream, args.capture)
        print({k: v for k, v in result.items() if k != "samples"}, flush=True)
        runs.append(result)
    (OUT / "animation.json").write_text(json.dumps(runs, indent=2))
