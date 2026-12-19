"""Compare the retained pan path and the normal UIKit path on a fresh Aidoku install."""
import argparse
from collections import Counter
from contextlib import contextmanager, ExitStack
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
from math import ceil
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


def gaps_ms(times):
    gaps = sorted((b - a) / 1000 for a, b in zip(times, times[1:]))
    if not gaps:
        return None, None, None
    return median(gaps), gaps[ceil(.95 * len(gaps)) - 1], gaps[-1]


def visible_metrics(log, start, end, wheel=False):
    samples = [(int(t), changed == "1") for t, changed, *_ in (line.split() for line in log.splitlines())
               if start <= int(t) <= end]
    times = [t for t, changed in samples if changed]
    # Count only the first animation, not the eventual UIKit correction.
    if wheel and times:
        times = [t for t in times if t < times[0] + 150000]
    duration = 150000 if wheel else end - start
    mid, p95, longest = gaps_ms(times)
    span = times[-1] - times[0] if times else 0
    repeats = sum(not changed and times[0] < t < times[-1] for t, changed in samples) if times else None
    return dict(first_visible_ms=(times[0] - start) / 1000 if times else None,
                changed_frames=len(times), visible_us=times,
                visible_hz=len(times) * 1e6 / duration,
                active_hz=(len(times) - 1) * 1e6 / span if span else None,
                repeated_samples_in_motion=repeats,
                missed_changes_60hz=max(0, round(duration * 60 / 1e6) - len(times)),
                median_visible_gap_ms=mid, p95_visible_gap_ms=p95, max_visible_gap_ms=longest)


LIST_FRAME = re.compile(rb"desktop DirectComposition list frame=(\d+) shift=(-?\d+) rows=(\d+) "
                        rb"animation_ms=(\d+) list_upload=(\d+) upload=(\d+)")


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
                   "--guest-env", "IUWP_FRAME_TIMING=1"]
        server = enabled and args.layer_server
        if server:
            command.extend(["--guest-env", "IUWP_LAYER_SERVER=1"])
        else:
            command.extend(["--guest-env", "IUWP_DIRECT_COMPOSITION=1",
                            "--guest-env", "IUWP_RETAINED_WINDOWS=1", "--guest-env", f"IUWP_ASYNC_LIST={int(enabled)}"])
        command.append(bundle / record["executable"])
        name = "composed" if enabled else "baseline"
        print(f"Starting {name}", flush=True)
        args.out.mkdir(parents=True, exist_ok=True)
        trace = args.out / f"{name}.log"
        with ExitStack() as stack:
            desktop = stack.enter_context(trial_desktop(args.capture))
            # Preserve the complete trace even on timeout or a failed pixel check.
            stack.callback(shutil.copyfile, self.work / "stderr.log", trace)
            app = stack.enter_context(desktop_window(command, self.work, desktop=desktop))
            phases, pending, lists = [], b"", []
            subtrees, client_rgb = Counter(), {}

            def reached(marker):
                nonlocal pending
                *lines, pending = (pending + app.trace.read()).split(b"\n")
                for line in lines:
                    match = re.search(rb"iUWPFrame \d+ ([\w-]+)", line)
                    if match:
                        phases.append(match[1].decode())
                        if phases[-1].startswith("subtree"):
                            subtrees[phases[-1]] += 1
                    if match := LIST_FRAME.search(line):
                        fields = ("frame", "shift", "rows", "animation_ms", "list_upload", "upload")
                        lists.append(dict(zip(fields, map(int, match.groups()))))
                return marker in phases

            def snapshot(tag):
                image = app.client_image()
                client_rgb[tag] = rgb(image)
                image = image.resize((390, 844))
                self.check_tab(image, 3, tag)
                image.save(args.out / f"{name}-{tag}.png")
                return image

            def capture(tag, duration):
                if not args.capture:
                    return None
                path = args.out / f"{name}-{tag}wgc.log"
                # A long/high-refresh capture can fill a pipe during the drag.
                with path.open("wb") as stream:
                    probe = stack.enter_context(subprocess.Popen(
                        [args.capture, str(app.hwnd), str(app.process.pid), str(duration)],
                        stdout=stream, creationflags=subprocess.CREATE_NO_WINDOW))
                app.wait(lambda: path.read_bytes().startswith(b"ready") or probe.poll() is not None,
                         "WGC initialization", 6, poll_ms=5)
                self.assertIsNone(probe.poll(), "WGC initialization failed")
                time.sleep(.08)
                return probe, path

            def visible(recording, start, end, wheel=False):
                probe, path = recording
                self.assertEqual(probe.wait(timeout=5), 0)
                _, log = path.read_text().split("\n", 1)
                path.write_text(log)
                return visible_metrics(log, start, end, wheel)

            def wait_edges():
                app.wait(lambda: reached("edges"), "list at rest", 30)
                app.wait(lambda: reached("submitted") and "submitted" in phases[phases.index("edges"):],
                         "final model", 10)

            app.wait(lambda: reached("submitted"), "first submission")
            app.click(.7, .966)
            app.wait(lambda: reached("settled"), "settings")
            before = snapshot("settings")
            wheels = []
            if args.wheel_animation:
                current = before
                for delta, tag in ((-120, "wheel-down"), (120, "wheel-up")):
                    wait_edges()
                    recording = capture(tag + "-", 650)
                    phases.clear()
                    lists.clear()
                    started = micros()
                    app.wheel(delta)
                    app.wait(lambda: reached("wheel"), "single wheel offset", 30)
                    app.wait(lambda: reached("submitted") and "submitted" in phases[phases.index("wheel"):],
                             "first wheel model frame", 30, poll_ms=5)
                    model = micros()
                    app.wait(lambda: reached("settled") and "settled" in phases[phases.index("wheel"):],
                             "wheel settled", 30)
                    settled = micros()
                    wait_edges()
                    image = snapshot(tag)
                    wheel = dict(delta=delta, post_us=started, first_model_ms=(model - started) / 1000,
                                 settled_ms=(settled - started) / 1000,
                                 shift=wheel_shift(current, image), rgb=rgb(image),
                                 list_frames=[row for row in lists if row["shift"]])
                    if recording:
                        wheel.update(visible(recording, started, min(settled, started + 500000), True))
                    wheels.append(wheel)
                    current = image
            recording = capture("", args.duration_ms + 600)
            phases.clear()
            lists.clear()
            # Full-speed changes of direction inside the 33 px edge cache.
            # Follow with a larger movement and wait for the authoritative result.
            app.post(0x201, 1, app.point(.5, .7))
            start = micros()
            posted = []
            for index in range(args.duration_ms * args.input_hz // 1000 + 1):
                target = start + index * 1000000 // args.input_hz
                time.sleep(max(0, (target - micros()) / 1e6))
                distance = 12 + abs(20 - (index * 60 / args.input_hz + 20) % 40)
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
            pan_lists = [row for row in lists if row["shift"]]
            app.post(0x200, 1, app.point(.5, .55))
            time.sleep(.04)
            released = micros()
            app.post(0x202, 0, app.point(.5, .5))
            app.wait(lambda: reached("released") and "submitted" in phases[phases.index("released"):],
                     "first frame after release", 30, poll_ms=5)
            release_model_ms = (micros() - released) / 1000
            app.wait(lambda: reached("settled") and "settled" in phases[phases.index("released"):],
                     "pan settled", 30)
            during = phases[:phases.index("released")]
            # 'settled' only means the refresh budget was consumed. Wait for
            # UIKit to stop decelerating and publish its list geometry again.
            # A bouncing list can publish edges one pixel before it rests.
            # Require two matching authoritative snapshots on different ticks.
            previous = None
            for _ in range(5):
                phases.clear()
                wait_edges()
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
            if recording:
                changes = visible(recording, posted[0], end)
            app.close()
        commits = []
        with trace.open("rb") as stream:
            for line in stream:
                match = re.search(rb"DirectComposition preview commit=(\d+) shift=(-?\d+) upload=(\d+)", line)
                if match and posted[0] <= int(match[1]) <= end:
                    commits.append(tuple(map(int, match.groups())))
        times = [t for t, _, _ in commits]
        mid, p95, longest = gaps_ms(times)
        result = dict(mode=name, posts_us=posted, commits=commits, guest_phases=during,
                      layer_server=server, list_frames=pan_lists, wheels=wheels,
                      client_rgb=client_rgb, subtree_events=subtrees,
                      input_hz=args.input_hz, duration_ms=(end - posted[0]) / 1000,
                      max_input_gap_ms=gaps_ms(posted)[-1], release_model_ms=release_model_ms,
                      hold_after_motion_ms=(held_until - end) / 1000,
                      first_commit_ms=(times[0] - posted[0]) / 1000 if times else None,
                      commits_in_pan=len(commits), median_gap_ms=mid, p95_gap_ms=p95,
                      max_gap_ms=longest, upload_bytes=sum(c[2] for c in commits),
                      paints=during.count("paint"), layouts=during.count("layout"),
                      subtree_paints=during.count("subtree-painted"),
                      deferred_pans=during.count("composed-pan"), shift=wheel_shift(before, preview),
                      settings=rgb(before), scrolled=rgb(after), restored=rgb(restored))
        if recording:
            result.update(changes)
        (args.out / f"{name}.json").write_text(json.dumps(result, indent=2))
        print({k: v for k, v in result.items() if not isinstance(v, list)}, flush=True)
        for wheel in wheels:
            print({k: v for k, v in wheel.items() if not isinstance(v, list)}, flush=True)
        self.assertIsNotNone(ImageChops.difference(before, after).getbbox())
        self.assertEqual(result["settings"], result["restored"])
        self.assertEqual(client_rgb["settings"], client_rgb["restored"])
        if recording:
            self.assertTrue(result["changed_frames"], "no visible change inside the scrolling list")
        for wheel in wheels:
            self.assertGreater(wheel["shift"] * wheel["delta"], 0)
            if recording:
                self.assertTrue(wheel["changed_frames"], "no visible wheel motion")
        if wheels:
            self.assertEqual(result["settings"], wheels[-1]["rgb"])
            self.assertEqual(client_rgb["settings"], client_rgb["wheel-up"])
        if server:
            self.assertGreater(subtrees["subtree-sent"], 0)
            self.assertGreater(len(pan_lists), 1, "no sustained DirectComposition list movement")
            self.assertFalse(any(upload for _, _, upload in commits[1:]), "texture reupload during pan")
            for wheel in wheels:
                self.assertTrue(any(row["animation_ms"] == 150 for row in wheel["list_frames"]),
                                "no independent 150 ms wheel animation")
                if recording:
                    self.assertGreater(wheel["changed_frames"], 1, "no intermediate wheel frames")
            for frames in [pan_lists, *(wheel["list_frames"] for wheel in wheels)]:
                self.assertFalse(any(row["list_upload"] or row["upload"] for row in frames[1:]),
                                 "additional texture upload during a list movement")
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
    parser.add_argument("--layer-server", action="store_true", help="Enable the candidate list server")
    parser.add_argument("--candidate-only", action="store_true", help="Skip the separate baseline install")
    parser.add_argument("--wheel-animation", action="store_true", help="Test single wheel notches before dragging")
    parser.add_argument("--input-hz", type=int, default=60)
    parser.add_argument("--duration-ms", type=int, default=1000)
    args = parser.parse_args()
    if not (1 <= args.input_hz <= 1000 and 100 <= args.duration_ms <= 60000):
        parser.error("expected 1-1000 Hz and 100-60000 ms")
    trial = Trial()
    try:
        if args.candidate_only:
            trial.measure(args, True)
        else:
            first = trial.measure(args, not args.baseline_first)
            second = trial.measure(args, args.baseline_first)
            for stage in ("settings", "scrolled", "restored"):
                trial.assertEqual(first[stage], second[stage], stage)
            trial.assertEqual(first["client_rgb"], second["client_rgb"])
            trial.assertEqual([w["rgb"] for w in first["wheels"]], [w["rgb"] for w in second["wheels"]])
    finally:
        trial.doCleanups()
