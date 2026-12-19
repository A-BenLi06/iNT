"""Check ioswine's in-process pasteboard fixture or run its standalone client against iUWP."""
import argparse
from contextlib import ExitStack
import re
import time
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

from ioswine_probe import ROOT, REVISION

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host, location

NAME = "PasteboardProbe"


def build(repo, output, client=False, *, general=False):
    """Build the client alone (probe.mk) or the in-process fixture (pasted.mk)."""
    if client:
        output = output / "client"
    app = output / (NAME + ".app")
    app.mkdir(parents=True, exist_ok=True)
    exe = app / NAME
    probe = Path("tests/apps") / NAME
    paste = Path("guest/pasteboard")
    kernel = Path("libsystem_kernel/src")
    if client:
        sources = [probe / ("local_pasteboard.m" if general else "main.m")]
        headers = [probe / "PasteboardAPI.h", Path("tests/apps/TapLamp/UIKitAPI.h")]
        stubs = [probe / "UIKit.tbd", probe / "Foundation.tbd", probe / "libobjc.tbd",
                 Path("tests/apps/TapLamp/CoreFoundation.tbd"), probe / "libSystem.tbd"]
    else:
        sources = [probe / "pasted/probe.m", probe / "pasted/service.m", paste / "provider.m",
                   paste / "bridge_adapter.c", kernel / "pasteboard_bridge.c"]
        headers = [probe / "pasted/service.h", paste / "PastedAPI.h", paste / "provider.h",
                   paste / "bridge_adapter.h", kernel / "pasteboard_bridge.h"]
        stubs = [paste / "stubs" / (lib + ".tbd") for lib in
                 ("CoreFoundation", "Foundation", "Pasteboard", "libSystem", "libobjc")]
        stubs.append(probe / "UIKit.tbd")
    with tempfile.TemporaryDirectory(prefix="iuwp-pasted-src-") as folder:
        work = Path(folder)
        for path in (*sources, *headers, *stubs, probe / "Info.plist"):
            dest = work / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            if general and path == sources[0]:
                shutil.copyfile(ROOT / "tests/system/local_pasteboard.m", dest)
            else:
                dest.write_bytes(subprocess.check_output(["git", "-C", repo, "--no-lazy-fetch", "show",
                                                          f"{REVISION}:{path.as_posix()}"]))

        if general:
            system = work / probe / "libSystem.tbd"
            system.write_text(system.read_text().replace("_printf,", "_open, _close, _printf,"))
        zig = ROOT / ".venv/Lib/site-packages/ziglang"
        objects = []
        for source in sources:
            flags = ["-fobjc-arc"] if source.suffix == ".m" else []
            if source.name == "pasteboard_bridge.c":
                flags.append("-DPASTEBOARD_BRIDGE_GUEST_DARWIN")
            obj = source.stem + ".o"
            subprocess.run([zig / "zig.exe", "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding",
                            "-nostdlib", "-fno-stack-protector", "-fblocks", "-O2", "-Itests", "-isystem",
                            zig / "lib/include", "-Wall", "-Wextra", "-Werror", "-I", kernel, "-I", paste,
                            *flags, "-c", source, "-o", obj], cwd=work, check=True)
            objects.append(obj)
        lld = shutil.which("ld64.lld")
        link = [lld] if lld else [ROOT / ".cache/rust-lld.exe", "-flavor", "darwin"]
        subprocess.run([*link, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, *objects, *stubs],
                       cwd=work, check=True)
        shutil.copyfile(work / probe / "Info.plist", app / "Info.plist")
    return exe


def package_general(repo, work, archive):
    program = build(repo, work, client=True, general=True)
    info = program.parent / "Info.plist"
    with ZipFile(archive, "x") as package:
        for file in (program, info):
            package.write(file, f"Payload/{program.parent.name}/{file.name}")
    return program, info


def observe_tree(stack, launcher, log):
    """Pin each Windows process before testing a crash, including the private worker."""
    import _winapi
    import ctypes

    deadline = time.monotonic() + 50
    while True:
        data = log.read_bytes()
        if launcher.poll() is not None or time.monotonic() > deadline:
            raise AssertionError((launcher.returncode, data[-1200:]))
        if b"path=/Data/continue" in data and data.count(b"ipc=entry size=196608") >= 2:
            break
        time.sleep(.02)

    def child(label, parent, terminate=False):
        [pid] = re.findall(label + rb" pid=(\d+)", data)
        pid = int(pid)
        handle = _winapi.OpenProcess(0x100400 | int(terminate), False, pid)
        stack.callback(_winapi.CloseHandle, handle)
        info = (ctypes.c_size_t * 6)()
        query = ctypes.windll.ntdll.NtQueryInformationProcess
        if (query(ctypes.c_void_p(handle), 0, info, ctypes.sizeof(info), None)
                or info[4] != pid or info[5] != parent or _winapi.WaitForSingleObject(handle, 0) == 0):
            raise RuntimeError("unexpected process in pasteboard session")
        return pid, handle

    daemon = child(b"pasteboard-session", launcher.pid)
    worker = child(b"service-start", daemon[0])
    app = child(b"pasteboard-client", launcher.pid, True)
    if launcher.poll() is not None or _winapi.WaitForSingleObject(daemon[1], 0) == 0:
        raise RuntimeError("session exited before crash test")
    return app, daemon, worker


class Pasteboard(unittest.TestCase):
    def launch(self, program, *flags, code=0):
        run = subprocess.run([options.host.resolve(), "--sysroot", options.sysroot.resolve(), "--network", "off",
                              "--timeout-ms", "90000", "--instruction-limit", "1000000000",
                              *flags, program.resolve()], capture_output=True, timeout=105)
        self.assertEqual(run.returncode, code, (run.stdout, run.stderr[-1500:]))
        return run.stdout.decode().splitlines()

    def test_fixture(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-pasted-app-") as folder:
            program = build(options.ioswine, Path(folder))
            flags = ["--guest-env", "IOSWINE_PASTED_PROBE=1"]
            self.assertEqual(self.launch(program, *flags, code=2), [
                "PasteboardPasted: listener lookup failed status=1102",
                "PasteboardPasted: framework hello failed",
                "PasteboardPasted: result=2"])
            output = self.launch(program, *flags, "--local-pasteboard")

        lines = [s.removeprefix("PasteboardPasted: ") for s in output]
        self.assertNotIn("clipboard bridge opt-in enabled", lines)
        self.assertEqual(lines[:3], ["listener published; framework hello", "same-process peer accepted",
                                     "framework hello returned from fixture"])
        # UIKit can satisfy reads from cache. Require a successful provider
        # callback for each board after its nonempty save, before its public read.
        events = iter(lines)
        for board in (0, 1):
            self.assertIn(f"save board={board} items=1 endpoint=1", events, lines)
            self.assertIn(f"load board={board}", events, lines)
            self.assertEqual(next(events, None), "provider bytesAccepted=1 error=0", lines)
            self.assertIn(f"public read board={board} saved=1 exact=1 countAdvanced=1", events, lines)
        for event in ("deleted named", "lookup board=0 create=0 found=0",
                      "named=1 general=1 namedDeleted=1", "localGeneral", "localGeneralMetadata=1 error=0"):
            self.assertIn(event, events, lines)
        self.assertEqual(list(events), ["result=0"])

    def test_client(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-pasteboard-client-") as folder:
            program = build(options.ioswine, Path(folder), client=True)
            home = (Path(folder) / "home").resolve()
            home.mkdir()
            info = plistlib.loads((program.parent / "Info.plist").read_bytes())
            flags = ["--local-pasteboard", "--uikit-runtime", options.runtime.resolve(),
                     "--home", home, "--bundle-id", info["CFBundleIdentifier"]]
            # The unmodified client has a separate mode for checking service
            # registration, without asking UIKit to create a board.
            lookup = ["--guest-env", "IOSWINE_PASTEBOARD_SERVICE_ONLY=1"]
            self.assertIn("PasteboardProbe: bootstrapStatus=1102 hasPort=0",
                          self.launch(program, *lookup, code=2))
            self.assertIn("PasteboardProbe: bootstrapStatus=0 hasPort=1",
                          self.launch(program, *flags, *lookup))
            output = self.launch(program, *flags)

        lines = [s.removeprefix("PasteboardProbe: ") for s in output]
        for event in ("existedBefore=0 begin named lookup create=1", "boardExists=1",
                      "setReturned=1 begin string", "getReturned=1 stringPresent=1 matchesFixture=1"):
            self.assertIn(event, lines)
        self.assertTrue(any(s.startswith("after=") and s.endswith(" advanced=1") for s in lines), lines)
        self.assertEqual(lines[-3:], ["removeReturned=1 begin named lookup create=0", "removed=1", "result=0"])

    def test_general(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-general-") as folder:
            work = Path(folder)
            ipa = work / "General.ipa"
            program, info = package_general(options.ioswine, work, ipa)
            identifier = plistlib.loads(info.read_bytes())["CFBundleIdentifier"]
            cli = [sys.executable, "-B", ROOT / "tools/ipa.py", "--library", work / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True, timeout=20)
            flags = ["--isolated-pasteboard", "--trace"] if options.isolated else ["--local-pasteboard"]
            if options.parallel:
                import _winapi

                # Skip the Windows venv redirector so the Popen PID is the
                # actual parent of the host and supervisor we validate.
                cli[0] = sys._base_executable
                second = identifier + ".second"
                metadata = plistlib.loads(info.read_bytes())
                metadata["CFBundleIdentifier"] = second
                with ZipFile(work / "Second.ipa", "x") as package:
                    package.write(program, f"Payload/{program.parent.name}/{program.name}")
                    package.writestr(f"Payload/{program.parent.name}/Info.plist", plistlib.dumps(metadata))
                subprocess.run([*cli, "install", work / "Second.ipa"], capture_output=True, check=True, timeout=20)
                with ExitStack() as stack:
                    def start(bundle, *args):
                        log = work / (bundle + ".log")
                        errors = stack.enter_context(log.open("wb"))
                        proc = stack.enter_context(subprocess.Popen(
                            [*cli, "run", "--network", "off", "--sysroot", options.sysroot.resolve(),
                             "--timeout-ms", "75000", "--instruction-limit", "2400000000", *flags, bundle, *args],
                            stdout=subprocess.PIPE, stderr=errors))
                        return proc, observe_tree(stack, proc, log), log

                    first, a, _ = start(identifier, "hold")
                    other, b, log = start(second, "hold")
                    self.assertEqual(len({pid for pid, _ in a + b}), 6)
                    print("client/session/worker", [pid for pid, _ in a], [pid for pid, _ in b])
                    for _, handle in a + b:
                        self.assertEqual(_winapi.WaitForSingleObject(handle, 0), _winapi.WAIT_TIMEOUT)
                    _winapi.TerminateProcess(a[0][1], 23)
                    self.assertEqual(first.wait(timeout=10), 23)
                    for _, handle in a:
                        self.assertEqual(_winapi.WaitForSingleObject(handle, 1000), 0)
                    # Release the survivor only once the entire first tree exited.
                    (location(work / "apps", second) / "data" / "continue").touch()
                    output, _ = other.communicate(timeout=60)
                    self.assertEqual(other.returncode, 0, log.read_bytes()[-1200:])
                    self.assertIn(b"256 KiB limit, replacement", output)
                    self.assertEqual(log.read_bytes().count(b"service-start pid="), 1)
                    self.assertGreaterEqual(log.read_bytes().count(b"ipc=entry size=262144"), 2)
                    for _, handle in b:
                        self.assertEqual(_winapi.WaitForSingleObject(handle, 1000), 0)
                return
            for launch in range(2):
                run = subprocess.run([*cli, "run", "--host", options.host.resolve(), "--network", "off",
                                      "--sysroot", options.sysroot.resolve(), "--timeout-ms", "60000",
                                      "--instruction-limit", "1000000000", *flags, identifier],
                                     capture_output=True, timeout=75)
                self.assertEqual(run.returncode, 0, (launch, run.stdout, run.stderr[-1200:]))
                if options.isolated:
                    self.assertEqual(run.stderr.count(b"service-start pid="), 1)
                    for event in (b"ipc=aux size=40", b"ipc=entry size=196608", b"ipc=entry size=262144"):
                        self.assertGreaterEqual(run.stderr.count(event), 2)
                self.assertEqual(run.stdout.splitlines(), [
                    b"private general board: empty, Unicode, 192 KiB, 256 KiB limit, replacement"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path, nargs="?")
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--parallel", action="store_true", help="crash one of two isolated clients during OOL transfers")
    parser.add_argument("--isolated", action="store_true", help="run the managed service through the IPA launcher")
    parser.add_argument("--client", action="store_true", help="use the independent named-board client")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build/Runtime", help="UIKit runtime for --client")
    parser.add_argument("--build-only", action="store_true", help="leave the app in build/ without running it")
    parser.add_argument("--package-probe", type=Path, help="build the general-board smoke-test IPA without running it")
    options, rest = parser.parse_known_args()
    if options.parallel:
        options.isolated = True
    if options.package_probe:
        with tempfile.TemporaryDirectory(prefix="int-portable-pasteboard-probe-") as temporary:
            package_general(options.ioswine, Path(temporary), options.package_probe.resolve())
    elif options.build_only:
        print(build(options.ioswine, ROOT / "build", options.client))
    elif options.sysroot is None:
        parser.error("supply a local iOS system directory or use --build-only")
    else:
        test = ["Pasteboard.test_client", "Pasteboard.test_general"] if options.client else "Pasteboard.test_fixture"
        if options.isolated:
            test = ["Pasteboard.test_general"]
        unittest.main(defaultTest=test, argv=[sys.argv[0], *rest])
