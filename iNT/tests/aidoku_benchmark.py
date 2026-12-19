"""Time clean Aidoku launches, optionally alternating two translated hosts."""
import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
from statistics import median
import subprocess
import time
import unittest

from PIL import Image, ImageChops

from aidoku import InstalledAidoku
from ipa import HOST, launcher


def report_profile(host, log):
    # Only count the first launch and first tap. A later scroll or window
    # restore can generate its own release/compose markers.
    counts = {stage: Counter() for stage in ("launch", "tap", "after-release", "compose")}
    stage = "launch"
    with log.open("rb") as stream:
        for line in stream:
            fields = line.strip().split(maxsplit=2)
            if len(fields) != 3:
                continue
            kind, address, value = fields
            if kind == b"iUWPGuestPC" and stage:
                counts[stage][value.decode(errors="replace"), int(address, 16)] += 1
            elif kind == b"iUWPFrame":
                if stage == "launch" and value == b"submitted":
                    stage = None
                elif not stage and value == b"input":
                    stage = "tap"
                elif stage == "tap" and value == b"released":
                    stage = "after-release"
                elif stage == "after-release" and value == b"compose":
                    stage = "compose"
                elif stage == "compose" and value == b"deferred":
                    counts["after-release"].update(counts["compose"])
                    counts["compose"].clear()
                    stage = "after-release"
                elif stage == "compose" and value == b"submitted":
                    break
    if not counts["launch"]:
        raise AssertionError("host produced no guest PC samples")
    for phase, hits in counts.items():
        n = sum(hits.values())
        images, regions = Counter(), Counter()
        peaks = {}
        for (name, pc), count in hits.items():
            images[name] += count
            # Group adjacent translation blocks even without private symbols.
            region = (name, pc & ~0xfff)
            regions[region] += count
            if region not in peaks or count > peaks[region][1]:
                peaks[region] = pc, count
        top = " ".join(f"{name}={count/n:.1%}" for name, count in images.most_common(6))
        print(f"{host.name} {phase} samples={n} {top}", flush=True)
        for region, count in regions.most_common(4):
            pc, peak = peaks[region]
            print(f"  {region[0]} region={region[1]:#x} hits={count} ({count/n:.1%}) "
                  f"peak-pc={pc:#x} peak-hits={peak}", flush=True)


def report_translation(host, log, *, profile_dispatch=False):
    width = 23 if profile_dispatch else 8
    rows = {}
    with log.open("rb") as stream:
        for line in stream:
            fields = line.split()
            if len(fields) != width + 2 or fields[0] != b"iNTCpuPhase":
                continue
            phase = fields[1]
            sample = tuple(map(int, fields[2:]))
            if phase == b"submitted" and "first" not in rows:
                rows["first"] = sample
            elif phase == b"input" and "first" in rows and "tap" not in rows:
                rows["tap"] = sample
            elif phase == b"released" and "tap" in rows and "released" not in rows:
                rows["released"] = sample
            elif phase == b"compose" and "released" in rows:
                rows["compose"] = sample
            elif phase == b"submitted" and "compose" in rows:
                rows["settings"] = sample
                break
    anchors = ["first", "tap", "released", "compose", "settings"]
    if not all(key in rows for key in anchors):
        raise AssertionError(f"missing Unicorn translation timings: {set(anchors) - rows.keys()}")
    sections = [
        ("launch", (0,) * width, rows["first"]),
        ("tap-to-release", rows["tap"], rows["released"]),
        ("release-to-compose", rows["released"], rows["compose"]),
        ("compose-to-submit", rows["compose"], rows["settings"]),
    ]
    for stage, a, b in sections:
        delta = [y - x for x, y in zip(a, b)]
        total, emu, translate, intr, sched, waits, blocks, unwound = delta[:8]
        other = total - emu - sched
        dispatch = emu - translate - intr
        schedule = sched - waits
        if min(total, translate, intr, dispatch, waits, schedule, other, blocks, unwound) < 0:
            raise AssertionError(f"overlapping CPU timing intervals in {stage}: {a} {b}")
        def ms(ns):
            return f"{ns / 1e6:.3f}ms"
        print(f"{host.name} cpu stage={stage} wall={ms(total)} translate={ms(translate)} "
              f"translate-share={translate / total:.1%} blocks={blocks} unwound={unwound} "
              f"dispatch-execution={ms(dispatch)} traps={ms(intr)} wait={ms(waits)} "
              f"scheduler={ms(schedule)} other-host={ms(other)}", flush=True)
        if profile_dispatch:
            if any(count < 0 for count in delta[8:]):
                raise AssertionError(f"dispatch counters reversed in {stage}: {a} {b}")
            for offset, branch in enumerate(("generic", "br", "blr", "ret")):
                fast, slow, exit_tb = delta[8 + 3 * offset:11 + 3 * offset]
                print(f"{host.name} dispatch stage={stage} branch={branch} fast={fast} "
                      f"fallback={slow} exit={exit_tb}", flush=True)
            lookups, misses, links = delta[-3:]
            print(f"{host.name} dispatch stage={stage} loop-lookups={lookups} "
                  f"loop-misses={misses} link-attempts={links}", flush=True)


def memory_counters(handle):
    import ctypes as ct
    from ctypes import wintypes as wt

    class Counters(ct.Structure):
        # PROCESS_MEMORY_COUNTERS, including the two leading DWORDs.
        _fields_ = [("cb", wt.DWORD), ("faults", wt.DWORD),
                    ("working_set", ct.c_size_t * 2), ("pool", ct.c_size_t * 4),
                    ("commit", ct.c_size_t), ("peak_commit", ct.c_size_t)]

    counters = Counters()
    counters.cb = ct.sizeof(counters)
    if not ct.windll.kernel32.K32GetProcessMemoryInfo(wt.HANDLE(handle), ct.byref(counters), counters.cb):
        raise ct.WinError()
    return counters


def peak_commit_mib(handle):
    return memory_counters(handle).peak_commit / (1024 * 1024)


def wheel_shift(before, after):
    # Find the vertical translation of the icon column. Use a central band
    # so neither the fixed bars nor the newly exposed rows affect the fit.
    strip = before.crop((20, 240, 80, 650)).convert("L")
    column = after.crop((20, 170, 80, 720)).convert("L")

    def error(shift):
        moved = column.crop((0, 70 + shift, 60, 480 + shift))
        return sum(n * level for level, n in enumerate(ImageChops.difference(strip, moved).histogram()))

    # Prefer zero displacement on identical or featureless input.
    return min(range(-70, 71), key=lambda offset: (error(offset), abs(offset)))


class Benchmark(InstalledAidoku):
    def check_stability(self, app, reached, events):
        import _winapi
        import ctypes as ct
        from ctypes import wintypes as wt

        handle_count = ct.WinDLL("kernel32", use_last_error=True).GetProcessHandleCount
        handle_count.argtypes = [wt.HANDLE, ct.POINTER(wt.DWORD)]
        handle_count.restype = wt.BOOL
        start = time.monotonic()
        deadline = start + args.stability_seconds
        tab = 3
        for sample_at in range(0, args.stability_seconds + args.stability_interval, args.stability_interval):
            target = min(start + sample_at, deadline)
            delay_ms = max(0, int((target - time.monotonic()) * 1000 + .999))
            if _winapi.WaitForSingleObject(app.process.handle, delay_ms) != _winapi.WAIT_TIMEOUT:
                self.fail("Aidoku exited during the stability run")
            if sample_at:
                tab, x = (0, .1) if tab == 3 else (3, .7)
                reached(b"submitted")  # Consume any idle frames before posting input.
                events.clear()
                app.click(x, .966)
                app.wait(lambda: reached(b"released"), "stability input", 60)
                released = next(t for phase, t in events if phase == b"released")
                app.wait(lambda: reached(b"submitted", 3, released), "stability frame", 90)
            image = app.client_image().resize((390, 844))
            self.check_tab(image, tab, f"stability sample at {sample_at}s")
            memory = memory_counters(app.process.handle)
            handles = wt.DWORD()
            if not handle_count(app.process.handle, ct.byref(handles)):
                raise ct.WinError(ct.get_last_error())
            print("aidoku-stability " + json.dumps({
                "seconds": round(time.monotonic() - start, 3), "pid": app.process.pid, "tab": tab,
                "commitBytes": memory.commit, "peakCommitBytes": memory.peak_commit,
                "handles": handles.value, "rgbSha256": hashlib.sha256(image.tobytes()).hexdigest(),
            }), flush=True)
            if target == deadline:
                return

    def window_settings(self, host, command):
        from lifecycle import desktop_window

        # Use only the bridge clock for guest phases. Polling and PrintWindow
        # can lag the guest, especially on an inactive desktop.
        if args.reactivate:
            command.insert(1, "--reuse-window")
        start = time.perf_counter()
        with desktop_window(command, self.work) as app:
            events = []
            wheel_paints = []
            pending = b""

            def reached(name, count=1, since=0):
                nonlocal pending
                *lines, pending = (pending + app.trace.read()).split(b"\n")
                for line in lines:
                    if line.startswith(b"iUWPWheel "):
                        fields = line.split()
                        if len(fields) == 3 and fields[1].isdigit() and fields[2].removeprefix(b"-").isdigit():
                            wheel_paints.append((int(fields[1]), int(fields[2])))
                        continue
                    # --trace prefixes writes to stderr with syscall arguments.
                    start_marker = line.find(b"iUWPFrame ")
                    if start_marker < 0:
                        continue
                    fields = line[start_marker:].split()
                    if len(fields) == 3 and fields[0] == b"iUWPFrame" and fields[1].isdigit():
                        events.append((fields[2], int(fields[1])))
                return sum(phase == name and t >= since for phase, t in events) >= count

            app.wait(lambda: reached(b"submitted"), "first submission")
            first = time.perf_counter() - start
            launch_peak = peak_commit_mib(app.process.handle)
            app.click(.7, .966)
            app.wait(lambda: reached(b"released"), "settings tap")
            tap = next(t for phase, t in events if phase == b"input")
            release = next(t for phase, t in events if phase == b"released")
            app.wait(lambda: reached(b"submitted", 3, release), "settings and two follow-up frames")
            submit = next(t for p, t in events if p == b"submitted" and t >= release)
            compose = max(t for p, t in events if p == b"compose" and release <= t <= submit)
            image = app.client_image().resize((390, 844))
            settings_peak = peak_commit_mib(app.process.handle)
            self.check_tab(image, 3, "window settings")
            completed_wheels = []
            if args.wheel:
                current = image
                for delta in (-120, 120):
                    events.clear()
                    wheel_paints.clear()
                    started_us = time.perf_counter_ns() // 1000
                    started = started_us / 1e6
                    app.wheel(delta)
                    if args.wheel_overlap and delta > 0:
                        # The previous refresh has not polled the reverse input.
                        # Inspect after it arrives, before the new offset is drawn.
                        app.wait(lambda: reached(b"input"), "reverse wheel pickup", 10)
                        self.assertTrue(reached(b"settled"), "previous refresh missed the overlap")
                        preview = app.client_image().resize(image.size)
                        self.assertFalse(reached(b"submitted", 2), "reverse frame already submitted")
                        shift = wheel_shift(current, preview)
                        pickup = next(t for p, t in events if p == b"input")
                        # Compare the same interval with hosts that always paint
                        # edges. Include the queue check and the next timer turn.
                        painted = max((t for p, t in events if p == b"painted" and t <= pickup), default=None)
                        self.assertIsNotNone(painted, "reverse input arrived after visible layers finished")
                        edge = next((p.decode() for p, t in events if painted <= t <= pickup
                                     and p in (b"edges", b"skip-edges")), "no-edges")
                        print(f"{host.name} reverse shift across preceding refresh={shift} "
                              f"refresh={edge} painted-to-pickup={(pickup-painted)/1e6:.3f}s", flush=True)
                        self.assertGreater(shift, 0, "preceding refresh erased reverse wheel preview")
                    elif args.wheel_preview:
                        # Bound the observation window and verify that no
                        # UIKit frame contributed the displacement.
                        time.sleep(.025)
                        preview = app.client_image().resize(image.size)
                        elapsed = time.perf_counter() - started
                        self.assertFalse(reached(b"submitted"), "UIKit already redrew the list")
                        shift = wheel_shift(current, preview)
                        self.assertGreater(shift * delta, 0, "missing or reversed wheel preview")
                        self.assertIsNone(ImageChops.difference(current, preview).crop((0, 800, 390, 844)).getbbox())
                        print(f"{host.name} wheel={delta} preview-shift={shift} observed-at={elapsed:.3f}s", flush=True)
                    app.wait(lambda: reached(b"wheel"), "UIKit wheel offset", 10)
                    applied = next(t for p, t in events if p == b"wheel")
                    received = next(t for p, t in events if p == b"input")
                    if args.wheel_overlap and delta < 0:
                        app.wait(lambda: reached(b"compose", 2, applied), "wheel refresh started", 10)
                        refresh = max(t for p, t in events if p == b"compose")
                        app.wait(lambda: reached(b"paint", since=refresh), "wheel refresh painting", 10, poll_ms=5)
                        current = app.client_image().resize(image.size)
                        self.check_tab(current, 3, "before reverse wheel")
                        self.assertFalse(reached(b"settled", 1, applied), "refresh already finished")
                        scrolled = current
                        continue
                    app.wait(lambda: reached(b"settled", 1, applied), "wheel redraw", 15)
                    completed_wheels.append((delta, started_us, time.perf_counter_ns() // 1000))
                    if wheel_paints and not args.wheel_overlap:
                        # Count distinct painted positions, not WM_PAINT retries.
                        times = [t for i, (t, y) in enumerate(wheel_paints)
                                 if i == 0 or wheel_paints[i - 1][1] != y]
                        gaps = [b - a for a, b in zip(times, times[1:])]
                        print(f"{host.name} wheel={delta} preview-paints={len(times)} "
                              f"first={times[0]/1000:.1f}ms last={times[-1]/1000:.1f}ms "
                              f"median-gap={median(gaps)/1000 if gaps else 0:.1f}ms "
                              f"max-gap={max(gaps, default=0)/1000:.1f}ms", flush=True)
                    settled = next(t for p, t in events if p == b"settled" and t >= applied)
                    frames = [t for p, t in events if p == b"submitted" and applied <= t <= settled]
                    self.assertGreaterEqual(len(frames), 2)
                    rendered = frames[0]
                    self.assertFalse(any(p == b"reduced" and applied <= t <= rendered for p, t in events),
                                     "first wheel frame must be full size")
                    current = app.client_image().resize(image.size)
                    self.check_tab(current, 3, "after wheel")
                    diff = ImageChops.difference(image, current).crop((20, 160, 370, 735)).convert("L")
                    changed = sum(diff.histogram()[24:])
                    if delta < 0:
                        scrolled = current
                        self.assertGreater(changed, 1000)
                    else:
                        self.assertLess(changed, 1000)
                    print(f"{host.name} wheel={delta} input-to-offset={(applied-received)/1e6:.3f}s "
                          f"input-to-submit={(rendered-received)/1e6:.3f}s "
                          f"frames={len(frames)} guest-submit-span={(frames[-1]-rendered)/1e6:.3f}s "
                          f"input-to-settled={(settled-received)/1e6:.3f}s changed={changed} "
                          f"RGB={hashlib.sha256(current.tobytes()).hexdigest()}", flush=True)
                if args.wheel_inflight:
                    for phase in (b"input", b"layout", b"paint", b"refresh"):
                        events.clear()
                        app.wheel(-120)
                        if phase == b"refresh":
                            app.wait(lambda: reached(b"submitted"), "first wheel frame", 10, poll_ms=5)
                            # Only a few milliseconds separate compose and paint.
                            app.wait(lambda: reached(b"compose", 2), "idle refresh", 1, poll_ms=0)
                        else:
                            app.wait(lambda: reached(phase), f"initial {phase.decode()}", 10, poll_ms=5)
                            self.assertFalse(reached(b"submitted"), "missed first paint")
                        app.wheel(120)
                        app.wait(lambda: reached(b"input", 2), "reverse input", 10)
                        pickup = [t for p, t in events if p == b"input"][1]
                        prior = [p for p, t in events if t < pickup]
                        first_input = next(t for p, t in events if p == b"input")
                        if phase == b"input":
                            self.assertIn(b"wheel", prior)
                            self.assertNotIn(b"layout", prior)
                        else:
                            sample = max(t for p, t in events if p == b"sample" and t < pickup)
                            print(f"{host.name} reverse during {phase.decode()} "
                                  f"sample-to-pickup={(pickup-sample)/1e6:.3f}s", flush=True)
                        if phase == b"layout":
                            self.assertIn(b"skip-wheel", prior)
                            self.assertNotIn(b"paint", prior)
                            self.assertNotIn(b"submitted", prior)
                        elif phase == b"refresh":
                            self.assertIn(b"skip-wheel", prior)
                            self.assertNotIn(b"paint", prior[prior.index(b"submitted") + 1:])
                            self.assertEqual(prior.count(b"submitted"), 1)
                        elif phase == b"paint":
                            self.assertEqual(prior.count(b"submitted"), 1)
                            preview = app.client_image().resize(image.size)
                            shift = wheel_shift(scrolled, preview)
                            self.assertGreater(shift, 0, "first frame lost the queued reverse movement")
                        app.wait(lambda: reached(b"settled"), "return after fast reversal", 15)
                        if phase == b"input":
                            rendered = next(t for p, t in events if p == b"submitted")
                            self.assertEqual(sum(p == b"wheel" and t < rendered for p, t in events), 2)
                            self.assertEqual(sum(p == b"layout" and t < rendered for p, t in events), 1)
                            print(f"{host.name} reverse during offset "
                                  f"first-input-to-pickup={(pickup-first_input)/1e6:.3f}s "
                                  f"first-input-to-submit={(rendered-first_input)/1e6:.3f}s", flush=True)
                        restored = app.client_image().resize(image.size)
                        self.check_tab(restored, 3, "after fast reversal")
                        diff = ImageChops.difference(image, restored).crop((20, 160, 370, 735)).convert("L")
                        self.assertLess(sum(diff.histogram()[24:]), 1000)
            drag_end_us = 0
            if args.scroll:
                events.clear()

                def before_up():
                    nonlocal drag_end_us
                    drag_end_us = time.perf_counter_ns() // 1000
                    reached(b"submitted")
                    print(f"{host.name} before-Win32-up={sum(p == b'submitted' for p, t in events)} "
                          f"submissions in {time.perf_counter()-drag_start:.3f}s", flush=True)

                drag_start_us = time.perf_counter_ns() // 1000
                drag_start = drag_start_us / 1e6
                if args.drag_preview:
                    # Hold after two moves until UIKit draws the new list.
                    app.post(0x201, 1, app.point(.5, .75))
                    for y in (.70, .62):
                        time.sleep(.04)
                        app.post(0x200, 1, app.point(.5, y))
                    app.wait(lambda: reached(b"preview"), "live drag preview", 15)
                    live = next(t for p, t in events if p == b"preview")
                    app.wait(lambda: reached(b"submitted", since=live), "live drag frame", 15)
                    time.sleep(.04)
                    held = app.client_image().resize(image.size)
                    started = time.perf_counter()
                    # Only 33 px of upward travel on this short list. Reverse
                    # while held instead of asking for more overscroll.
                    app.post(0x200, 1, app.point(.5, .69))
                    time.sleep(.035)
                    moved = app.client_image().resize(image.size)
                    observed = time.perf_counter() - started
                    self.assertFalse(reached(b"submitted", 2, live), "another UIKit frame arrived")
                    shift = wheel_shift(held, moved)
                    print(f"{host.name} continued drag shift={shift} observed-at={observed:.3f}s", flush=True)
                    self.assertGreater(shift, 5, "movement stopped at the live drag frame")
                    before_up()
                    app.post(0x202, 0, app.point(.5, .30))
                else:
                    app.drag((.5, .75), (.5, .30), duration=args.drag_ms / 1000, before_up=before_up)
                app.wait(lambda: reached(b"released"), "scroll release")
                drag_release = next(t for p, t in events if p == b"released")
                drag_input = next(t for p, t in events if p == b"input")
                during = sum(p == b"submitted" and t < drag_release for p, t in events)
                app.wait(lambda: reached(b"submitted", 3, drag_release), "scroll and follow-up frames")
                frames = [t for p, t in events if p == b"submitted" and t >= drag_release]
                elapsed = time.perf_counter() - drag_start
                drag_submit = next(t for p, t in events if p == b"submitted" and t >= drag_input)
                after = app.client_image().resize(image.size)
                self.check_tab(after, 3, "after scroll")
                diff = ImageChops.difference(image, after).crop((20, 160, 370, 735)).convert("L")
                changed = sum(diff.histogram()[24:])
                self.assertGreater(changed, 1000, "Settings content did not visibly change")
                print(f"{host.name} before-scroll-release={during} submissions "
                      f"input-to-release={(drag_release-drag_input)/1e6:.3f}s "
                      f"input-to-first-submit={(drag_submit-drag_input)/1e6:.3f}s "
                      f"scroll-release-to-submit={(frames[0]-drag_release)/1e6:.3f}s "
                      f"drag-to-third-submit={elapsed:.3f}s changed={changed}", flush=True)
            if args.reactivate:
                original_size = app.client_size()
                app.relaunch([command[0], "--activate-window", self.work], expected=1)
                data = command[command.index("--home") + 1]
                launches = [command, [command[0], "--activate-window", data]]
                if args.shortcut:
                    launches.append([args.shortcut.resolve(), "--open", command[command.index("--bundle-id") + 1],
                                     "--library", data.parent.parent, "--sysroot", args.sysroot.resolve(),
                                     "--display", "390x844"])
                for launch in launches:
                    app.minimize(True)
                    begin = time.perf_counter()
                    app.relaunch(launch, library=launch[1] == "--open")
                    app.wait(lambda: app.client_size() == original_size, "restore client area", 5)
                    elapsed = time.perf_counter() - begin

                    def settings_visible():
                        restored = app.client_image().resize(image.size)
                        return self.pink_pixels(restored, (234, 831, 312, 844)) >= 20

                    app.wait(settings_visible, "restored settings", 5)
                    visible = time.perf_counter() - begin
                    self.check_tab(app.client_image().resize(image.size), 3, "restored settings")
                    print(f"{host.name} {launch[1]} restore={elapsed:.3f}s settings={visible:.3f}s", flush=True)
            if args.stability_seconds:
                self.check_stability(app, reached, events)
            app.close()
            if args.direct_composition:
                paints, uploaded = 0, 0
                previews = []
                with (self.work / "stderr.log").open("rb") as trace:
                    for line in trace:
                        if b"desktop paint " in line and b"backend=dcomp upload=" in line:
                            paints += 1
                            uploaded += int(line.rsplit(b"=", 1)[-1])
                        _, marker, fields = line.partition(b"desktop DirectComposition preview commit=")
                        if marker:
                            stamp, _, upload = fields.split()
                            previews.append((int(stamp), int(upload.removeprefix(b"upload="))))
                self.assertGreater(paints, 0, "Aidoku used the fallback instead of DirectComposition")
                print(f"{host.name} DirectComposition paints={paints} upload={uploaded} bytes", flush=True)
                # Count successful host transactions only during each measured
                # wheel gesture, independently of the guest frame markers.
                for delta, begin, end in completed_wheels:
                    commits = [(stamp, size) for stamp, size in previews if begin <= stamp <= end]
                    span = (commits[-1][0]-commits[0][0]) / 1000 if commits else 0
                    print(f"{host.name} DirectComposition wheel={delta} preview-commits={len(commits)} "
                          f"span={span:.3f}ms upload={sum(size for _, size in commits)} bytes", flush=True)
                if drag_end_us:
                    # Both host clocks use the Windows performance counter.
                    # Count only spatial preview commits before releasing input.
                    within_drag = [n for timestamp, n in previews if drag_start_us <= timestamp <= drag_end_us]
                    seconds = (drag_end_us - drag_start_us) / 1e6
                    print(f"{host.name} DirectComposition drag previews={len(within_drag)} "
                          f"commits/s={len(within_drag)/seconds:.2f} upload={sum(within_drag)} bytes", flush=True)
            if args.profile_guest:
                report_profile(host, self.work / "stderr.log")
            if args.profile_translation or args.profile_dispatch:
                report_translation(host, self.work / "stderr.log", profile_dispatch=args.profile_dispatch)
        delay = (submit - release) / 1e6
        digest = hashlib.sha256(image.tobytes()).hexdigest()
        print(f"{host.name} first={first:.3f}s tap-to-release={(release-tap)/1e6:.3f}s "
              f"tap-to-submit={(submit-tap)/1e6:.3f}s release-to-compose={(compose-release)/1e6:.3f}s "
              f"compose-to-submit={(submit-compose)/1e6:.3f}s release-to-submit={delay:.3f}s "
              f"launch-peak-commit={launch_peak:.1f}MiB settings-peak-commit={settings_peak:.1f}MiB "
              f"RGB={digest[:16]}", flush=True)
        return first, delay, digest

    def measure(self, host):
        _, identifier, home = self.install(args.ipa)
        record, bundle = launcher.installation(home, identifier)
        runtime = self.work / "Runtime"
        runtime.mkdir()
        launcher.stage_uikit(bundle, runtime)
        frame = self.work / "screen.bmp"
        command = [host.resolve(), "--bundle-id", identifier, "--display", "390x844",
                   "--sysroot", args.sysroot, "--home", launcher.prepare_data(home),
                   "--uikit-runtime", runtime]
        if args.window_settings:
            command.extend(["--window", "--guest-env", "IUWP_FRAME_TIMING=1"])
            if args.direct_composition:
                command.extend(["--trace", "--guest-env", "IUWP_DIRECT_COMPOSITION=1",
                                "--guest-env", "IUWP_RETAINED_WINDOWS=1"])
            return self.window_settings(host, [*command, bundle / record["executable"]])
        command.extend(["--timeout-ms", "360000", "--instruction-limit", "16000000000", "--frame", frame])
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
            metric = "release-to-submit" if args.window_settings else "total"
            print(f"{host} median first={first:.3f}s {metric}={total:.3f}s (n={len(runs)})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--compare", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--tabs", action="store_true", help="Switch tabs three times after launch")
    mode.add_argument("--window-settings", action="store_true",
                      help="Time a Win32 settings tap from UIKit release to the next frame submission")
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument("--profile-guest", action="store_true", help="Sample Unicorn guest PCs by dyld image")
    profile.add_argument("--profile-translation", action="store_true",
                         help="Record Unicorn translation, execution, traps and waits by launch/tap phase")
    profile.add_argument("--profile-dispatch", action="store_true",
                         help="Count Unicorn branch lookups, dispatcher entries and links by launch/tap phase")
    parser.add_argument("--shortcut", type=Path, help="Also reopen through the published iUWP.Library.exe")
    parser.add_argument("--reactivate", action="store_true", help="Measure reopening minimized Settings")
    parser.add_argument("--wheel-inflight", action="store_true",
                        help="Reverse during offset, layout, painting and the subsequent idle refresh")
    parser.add_argument("--wheel-overlap", action="store_true",
                        help="Reverse during the first wheel refresh and check preview continuity")
    parser.add_argument("--wheel-preview", action="store_true", help="Also check host motion before UIKit redraws")
    parser.add_argument("--wheel", action="store_true", help="Scroll Settings down and back with WM_MOUSEWHEEL")
    parser.add_argument("--drag-preview", action="store_true",
                        help="Verify movement continues after a live pan frame while held")
    parser.add_argument("--scroll", action="store_true", help="Drag the Win32 settings list after the tap")
    parser.add_argument("--direct-composition", action="store_true",
                        help="Verify the retained UIKit textures and traced DirectComposition path")
    parser.add_argument("--drag-ms", type=int, default=350, help="Duration of the ten-step scroll gesture")
    parser.add_argument("--stability-seconds", type=int, default=0,
                        help="Keep one Aidoku window alive and verify alternating tabs")
    parser.add_argument("--stability-interval", type=int, default=600,
                        help="Seconds between stability samples, with an extra sample at the deadline")
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    if not 0 <= args.stability_seconds <= 86400 or not 1 <= args.stability_interval <= 86400:
        parser.error("stability duration and interval must be within one day")
    if args.stability_seconds and not args.window_settings:
        parser.error("--stability-seconds requires --window-settings")
    if args.direct_composition and not args.window_settings:
        parser.error("--direct-composition requires --window-settings")
    if args.profile_translation:
        if not args.window_settings:
            parser.error("--profile-translation requires --window-settings")
        os.environ["IUWP_PROFILE_TRANSLATION"] = "1"
    if args.profile_dispatch:
        if not args.window_settings:
            parser.error("--profile-dispatch requires --window-settings")
        os.environ["IUWP_PROFILE_DISPATCH"] = "1"
    if args.profile_guest:
        if not args.window_settings:
            parser.error("--profile-guest requires --window-settings")
        os.environ["IUWP_PROFILE_GUEST"] = "1"
    if args.shortcut:
        if args.compare or args.host.resolve() != HOST.resolve() or not args.shortcut.is_file():
            parser.error("--shortcut requires a published library executable and the default host only")
        args.reactivate = True
    if args.reactivate and not args.window_settings:
        parser.error("--reactivate requires --window-settings")
    if args.wheel_overlap:
        args.wheel_preview = True
    if args.wheel_preview or args.wheel_inflight:
        args.wheel = True
    if args.wheel and not args.window_settings:
        parser.error("--wheel requires --window-settings")
    if args.drag_preview:
        args.scroll = True
    if args.scroll and not args.window_settings:
        parser.error("--scroll requires --window-settings")
    if args.drag_ms < 1:
        parser.error("--drag-ms must be positive")
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    unittest.main(argv=[__file__])
