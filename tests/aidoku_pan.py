"""Compare the retained pan path and the normal UIKit path on a fresh Aidoku install."""
import argparse
from contextlib import contextmanager, ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
from pathlib import Path
import re
import shutil
from statistics import median
import subprocess
import time

from PIL import ImageChops

from aidoku import InstalledAidoku
from aidoku_benchmark import wheel_shift
from ipa import BUILD, HOST, launcher
from lifecycle import desktop_window, user


@contextmanager
def trial_desktop(capture):
    if not capture:
        yield None  # lifecycle creates an isolated desktop
        return
    user.GetThreadDesktop.argtypes = [wt.DWORD]
    user.GetThreadDesktop.restype = wt.HDESK
    user.GetUserObjectInformationW.argtypes = [wt.HANDLE, ct.c_int, wt.LPVOID, wt.DWORD, ct.POINTER(wt.DWORD)]
    desktop = user.GetThreadDesktop(ct.WinDLL("kernel32").GetCurrentThreadId())
    name, size = ct.create_unicode_buffer(256), wt.DWORD()
    if not user.GetUserObjectInformationW(desktop, 2, name, ct.sizeof(name), ct.byref(size)):
        raise ct.WinError(ct.get_last_error())
    previous = user.SetThreadDpiAwarenessContext(-4)
    if not previous:
        raise ct.WinError(ct.get_last_error())
    try:
        yield name.value, desktop
    finally:
        user.SetThreadDpiAwarenessContext(previous)


def rgb(image):
    return hashlib.sha256(image.tobytes()).hexdigest()


def micros():
    return time.perf_counter_ns() // 1000


class Trial(InstalledAidoku):
    def measure(self, args, enabled):
        _, identifier, home = self.install(args.ipa)
        record, bundle = launcher.installation(home, identifier)
        runtime = self.work / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(bundle, runtime)
        shutil.copyfile(args.bridge, runtime / "iUWPUIKit.dylib")
        command = [args.host.resolve(), "--bundle-id", identifier, "--display", "390x844",
                   "--sysroot", args.sysroot.resolve(), "--home", launcher.prepare_data(home),
                   "--uikit-runtime", runtime, "--window", "--trace",
                   "--guest-env", "IUWP_FRAME_TIMING=1", "--guest-env", "IUWP_DIRECT_COMPOSITION=1",
                   "--guest-env", "IUWP_RETAINED_WINDOWS=1", "--guest-env", f"IUWP_ASYNC_LIST={int(enabled)}",
                   bundle / record["executable"]]
        name = "composed" if enabled else "baseline"
        print(f"Starting {name}", flush=True)
        args.out.mkdir(parents=True, exist_ok=True)
        with ExitStack() as stack:
            desktop = stack.enter_context(trial_desktop(args.capture))
            app = stack.enter_context(desktop_window(command, self.work, desktop=desktop))
            phases, pending = [], b""

            def reached(marker):
                nonlocal pending
                *lines, pending = (pending + app.trace.read()).split(b"\n")
                for line in lines:
                    match = re.search(rb"iUWPFrame \d+ ([\w-]+)", line)
                    if match:
                        phases.append(match[1].decode())
                return marker in phases

            def snapshot(tag):
                image = app.client_image().resize((390, 844))
                self.check_tab(image, 3, tag)
                image.save(args.out / f"{name}-{tag}.png")
                return image

            app.wait(lambda: reached("submitted"), "first submission")
            app.click(.7, .966)
            app.wait(lambda: reached("settled"), "settings")
            before = snapshot("settings")
            if args.capture:
                probe = stack.enter_context(subprocess.Popen(
                    [args.capture, str(app.hwnd), str(app.process.pid), "1600"],
                    stdout=subprocess.PIPE, text=True, creationflags=subprocess.CREATE_NO_WINDOW))
                if probe.stdout.readline().strip() != "ready":
                    self.fail(f"WGC initialization failed, exit {probe.wait(timeout=5)}")
                time.sleep(.08)
            phases.clear()
            # Full-speed changes of direction inside the 33 px edge cache.
            # Follow with a larger movement and wait for the authoritative result.
            app.post(0x201, 1, app.point(.5, .7))
            start = micros()
            posted = []
            for index in range(61):
                target = start + index * 1000000 // 60
                time.sleep(max(0, (target - micros()) / 1e6))
                distance = 12 + abs(20 - (index + 20) % 40)
                point = app.point(.5, .7 - distance / 844)
                posted.append(micros())
                app.post(0x200, 1, point)
            time.sleep(.016)
            end = micros()
            preview = app.client_image().resize(before.size)
            # Keep the button down until the guest drains even a slow input
            # queue. An already queued UP would suppress both preview paths.
            app.wait(lambda: reached("preview") or reached("composed-pan"), "live pan", 15, poll_ms=5)
            held_until = micros()
            app.post(0x200, 1, app.point(.5, .55))
            time.sleep(.04)
            app.post(0x202, 0, app.point(.5, .5))
            app.wait(lambda: reached("settled"), "pan settled", 30)
            self.assertIn("released", phases)
            during = phases[:phases.index("released")]
            # 'settled' only means the refresh budget was consumed. Wait for
            # UIKit to stop decelerating and publish its list geometry again.
            # A bouncing list can publish edges one pixel before it rests.
            # Require two matching authoritative snapshots on different ticks.
            previous = None
            for _ in range(5):
                phases.clear()
                app.wait(lambda: reached("edges"), "list at rest", 30)
                app.wait(lambda: reached("submitted") and "submitted" in phases[phases.index("edges"):],
                         "final model", 10)
                after = snapshot("scrolled")
                if previous == rgb(after):
                    break
                previous = rgb(after)
            else:
                self.fail("list did not come to rest")
            phases.clear()
            app.wheel(120)
            app.wait(lambda: reached("settled") or reached("wheel-ignored"), "return to top", 30)
            self.assertIn("wheel", phases)
            restored = snapshot("restored")
            app.close()
            if args.capture:
                output, _ = probe.communicate(timeout=5)
                self.assertEqual(probe.returncode, 0)
                visible = [int(t) for t, changed, *_ in (line.split() for line in output.splitlines())
                           if changed == "1" and posted[0] <= int(t) <= end]
                (args.out / f"{name}-wgc.log").write_text(output)
                self.assertTrue(visible, "no visible change inside the scrolling list")
        trace = args.out / f"{name}.log"
        shutil.copyfile(self.work / "stderr.log", trace)
        commits = []
        with trace.open("rb") as stream:
            for line in stream:
                match = re.search(rb"DirectComposition preview commit=(\d+) shift=(-?\d+) upload=(\d+)", line)
                if match and posted[0] <= int(match[1]) <= end:
                    commits.append(tuple(map(int, match.groups())))
        times = [t for t, _, _ in commits]
        gaps = [(b - a) / 1000 for a, b in zip(times, times[1:])]
        result = dict(mode=name, posts_us=posted, commits=commits, guest_phases=during,
                      hold_after_motion_ms=(held_until - end) / 1000,
                      first_commit_ms=(times[0] - posted[0]) / 1000 if times else None,
                      commits_in_pan=len(commits), median_gap_ms=median(gaps) if gaps else None,
                      max_gap_ms=max(gaps, default=None), upload_bytes=sum(c[2] for c in commits),
                      paints=during.count("paint"), layouts=during.count("layout"),
                      deferred_pans=during.count("composed-pan"), shift=wheel_shift(before, preview),
                      settings=rgb(before), scrolled=rgb(after), restored=rgb(restored))
        if args.capture:
            result.update(first_visible_ms=(visible[0] - posted[0]) / 1000,
                          changed_frames=len(visible), visible_us=visible,
                          max_visible_gap_ms=max(((b-a)/1000 for a, b in zip(visible, visible[1:])), default=None))
        (args.out / f"{name}.json").write_text(json.dumps(result, indent=2))
        print({k: v for k, v in result.items() if not isinstance(v, list)}, flush=True)
        self.assertIsNotNone(ImageChops.difference(before, after).getbbox())
        self.assertEqual(result["settings"], result["restored"])
        if enabled:
            self.assertGreater(result["deferred_pans"], 0)
            self.assertLess(result["shift"], 0)
            self.assertGreater(len(commits), 1)
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--bridge", type=Path, default=BUILD / "Runtime/iUWPUIKit.dylib")
    parser.add_argument("--out", type=Path, default=BUILD / "arch-pan")
    parser.add_argument("--capture", type=Path,
                        help="Run on the current desktop and measure this test window with capture.exe")
    parser.add_argument("--baseline-first", action="store_true", help="Reverse the order for a paired run")
    args = parser.parse_args()
    trial = Trial()
    try:
        first = trial.measure(args, not args.baseline_first)
        second = trial.measure(args, args.baseline_first)
        for stage in ("settings", "scrolled", "restored"):
            trial.assertEqual(first[stage], second[stage], stage)
    finally:
        trial.doCleanups()
