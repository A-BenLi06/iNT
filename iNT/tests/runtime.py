"""Black-box tests use actual ARM64 executables built from tests/guest."""
import argparse
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

HOST = default_host()


def run(image, *args):
    return subprocess.run([HOST, BUILD / image, *args],
                          capture_output=True, timeout=10)


class Runtime(unittest.TestCase):
    def test_anonymous_pipe_with_network_off(self):
        p = subprocess.run([HOST, "--network", "off", BUILD / "pipe"], capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_windows_file_watch(self):
        with tempfile.TemporaryDirectory() as folder:
            home = Path(folder)
            source, alias, moved = (home / name for name in ("external", "alias", "moved"))
            source.write_bytes(b"seed")
            with subprocess.Popen([HOST, "--home", home, BUILD / "vnode", "windows"],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as guest:
                def ready(index):
                    marker = home / f"ready{index}"
                    deadline = time.monotonic() + 6
                    while not marker.exists():
                        if guest.poll() is not None:
                            self.fail((index, guest.returncode, guest.communicate()))
                        if time.monotonic() >= deadline:
                            self.fail(f"guest did not request operation {index}")
                        time.sleep(0.01)
                try:
                    ready(0)
                    with source.open("r+b") as output:
                        output.write(b"EDIT")
                    ready(1)
                    with source.open("ab") as output:
                        output.write(b"!")
                    ready(2)
                    source.chmod(stat.S_IREAD)
                    ready(3)
                    source.chmod(stat.S_IREAD | stat.S_IWRITE)
                    ready(4)
                    alias.hardlink_to(source)
                    ready(5)
                    alias.unlink()
                    ready(6)
                    source.rename(moved)
                    ready(7)
                    moved.unlink()
                    self.assertEqual(guest.communicate(timeout=6), (b"", b""))
                    self.assertEqual(guest.returncode, 0)
                finally:
                    if guest.poll() is None:
                        guest.kill()
                        guest.communicate()

    def test_vector_io(self):
        with tempfile.TemporaryDirectory() as home:
            p = subprocess.run([HOST, "--home", home, BUILD / "vectorio"], capture_output=True, timeout=10)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"vector ok\n", b"vector ok\n"))
            self.assertEqual((Path(home) / "vector.bin").read_bytes(), b"abcdef")

    def test_shared_file_views(self):
        with tempfile.TemporaryDirectory() as home:
            p = subprocess.run([HOST, "--home", home, BUILD / "sharedfile"], capture_output=True, timeout=10)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"shared file ok\n", b""))
            expected = bytearray(49152)
            expected[16384:16388] = b"ABCD"
            expected[32767:32769] = b"ZE"
            expected[-1:] = b"F"
            self.assertEqual((Path(home) / "shared.bin").read_bytes(), expected)

    def test_data_operations(self):
        for guest, expected in (("dataops", b"data operations ok\n"), ("guarded", b"guarded file ok\n"),
                                ("duplicate", b"duplicate ok\n"), ("eventonly", b"event only ok\n"),
                                ("filepolicy", b"file policy ok\n"), ("vnode", b"vnode ok\n"),
                                ("kqvnode", b"kqvnode ok\n"), ("bulk", b"bulk ok\n")):
            with self.subTest(guest=guest), tempfile.TemporaryDirectory() as home:
                p = subprocess.run([HOST, "--home", home, BUILD / guest], capture_output=True, timeout=10)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, expected, b""))
                self.assertEqual(list(Path(home).iterdir()), [])

    def test_guest_environment_arguments(self):
        for options in (["--guest-env", "NO_VALUE"], ["--guest-env", "=missing"],
                        ["--guest-env", "HOME=/App"], ["--guest-env", "DYLD_INSERT_LIBRARIES=other"],
                        ["--guest-env", "TMPDIR=/tmp"], ["--guest-env", "CFFIXED_USER_HOME=/App"],
                        ["--guest-env", "IUWP_INTERACTIVE=1"],
                        ["--guest-env", "NAME=a", "--guest-env", "NAME=b"]):
            with self.subTest(options=options):
                guest = subprocess.run([HOST, *options, BUILD / "hello"], capture_output=True, timeout=10)
                self.assertNotEqual(guest.returncode, 0)
                self.assertIn(b"--guest-env", guest.stderr)
                self.assertEqual(guest.stdout, b"")

    def test_close_after_frame_requires_uikit(self):
        with tempfile.TemporaryDirectory() as tmp:
            capture = Path(tmp) / "never.bmp"
            for options in ([], ["--display", "320x480", "--frame", capture],
                            ["--uikit-runtime", tmp, "--display", "320x480"],
                            ["--uikit-runtime", tmp, "--frame", capture]):
                with self.subTest(options=options):
                    p = subprocess.run([HOST, "--close-after-frame", *options, BUILD / "hello"],
                                       capture_output=True, timeout=10)
                    self.assertEqual(p.returncode, 125)
                    self.assertIn(b"--close-after-frame requires", p.stderr)
                    self.assertFalse(capture.exists())

    def test_document_picker_requires_capture(self):
        for options in (["--wait-picker"], ["--cancel-picker"], ["--pick-file", "abc.txt"],
                        ["--pick-file", "a.txt", "--pick-file", "b.txt"]):
            with self.subTest(options=options):
                guest = subprocess.run([HOST, *options, BUILD / "hello"], capture_output=True, timeout=10)
                self.assertNotEqual(guest.returncode, 0)
                self.assertIn(b"--pick-file", guest.stderr)
                self.assertEqual(guest.stdout, b"")

    def test_picker_input_never_used_as_frame_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "样本.txt"
            source.write_bytes(b"protected")
            first = Path(tmp) / "first.txt"
            first.write_bytes(b"first")
            alias = Path(tmp) / "capture.bmp"
            alias.hardlink_to(source)
            for frame, selection in ((source, []), (alias, []), (alias, ["--pick-file", first])):
                guest = subprocess.run([HOST, "--display", "360x780", "--frame", frame,
                                        "--uikit-runtime", tmp, *selection, "--pick-file", source, BUILD / "hello"],
                                       capture_output=True, timeout=10)
                self.assertNotEqual(guest.returncode, 0)
                self.assertIn(b"--frame and --pick-file", guest.stderr)
                self.assertEqual(source.read_bytes(), b"protected")
            guest = subprocess.run([HOST, "--display", "360x780", "--frame", Path(tmp) / "new.bmp",
                                    "--uikit-runtime", tmp, *(["--pick-file", first] * 17), BUILD / "hello"],
                                   capture_output=True, timeout=10)
            self.assertEqual(guest.returncode, 2)
            self.assertIn(b"up to 16 files", guest.stderr)

    def test_desktop_lifetime_and_limits(self):
        # Create a real Win32 window without bringing it to the foreground.
        start = subprocess.STARTUPINFO()
        start.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        start.wShowWindow = subprocess.SW_HIDE

        def window(*args):
            return subprocess.run([HOST, "--window", *args], startupinfo=start,
                                  capture_output=True, timeout=10)

        guest = window(BUILD / "hello")
        self.assertEqual((guest.returncode, guest.stdout, guest.stderr),
                         (42, b"Hello from ARM64 iOS!\n", b""))
        for option, value in (("--timeout-ms", "30"), ("--instruction-limit", "100")):
            guest = window(option, value, BUILD / "traps", "loop")
            self.assertEqual(guest.returncode, 125)
            self.assertIn(b"execution budget", guest.stderr)

    def test_window_and_capture_are_exclusive(self):
        for flag, value in (("--frame", "out.bmp"), ("--tap", "0.5,0.5"), ("--wait-frames", "1")):
            p = subprocess.run([HOST, "--window", "--display", "320x480",
                                flag, value, BUILD / "hello"], capture_output=True, timeout=5)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"--window", p.stderr)

    def test_swipe_arguments(self):
        for value in ("0,0,1,0", "0,-.1,.1,.5", "0,0,nan,.5", "0,0,.1,inf", "0,0,,.5",
                      "0,0,.1", "0,0,.1,.5,0", ".5,.5,.5,.5", ""):
            with self.subTest(value=value):
                p = subprocess.run([HOST, "--swipe", value, BUILD / "hello"],
                                   capture_output=True, timeout=5)
                self.assertEqual(p.returncode, 125)
                self.assertIn(b"expected --swipe", p.stderr)
        for flags in ([], ["--window"]):
            p = subprocess.run([HOST, *flags, "--swipe", "0,.5,.8,.5", BUILD / "hello"],
                               capture_output=True, timeout=5)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"--frame", p.stderr)

    def test_frame_wait_arguments(self):
        for value in ("0", "-1", "4294967296", "1.5", "1x", "+2", " 1"):
            with self.subTest(value=value):
                p = subprocess.run([HOST, "--wait-frames", value, BUILD / "hello"],
                                   capture_output=True, timeout=5)
                self.assertEqual(p.returncode, 125)
                self.assertIn(b"expected --wait-frames", p.stderr)
        p = subprocess.run([HOST, "--wait-frames", "1", BUILD / "hello"], capture_output=True, timeout=5)
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"--frame", p.stderr)

    def test_immediate_flags_and_branches(self):
        p = run("traps", "zero")
        self.assertEqual(p.returncode, 0, p.stderr)

    def test_execution_limits(self):
        for option, value in (("--timeout-ms", "0"), ("--timeout-ms", "4294967296"),
                              ("--instruction-limit", "-1"), ("--instruction-limit", "1e8")):
            with self.subTest(option=option, value=value):
                p = subprocess.run([HOST, option, value, BUILD / "hello"],
                                   capture_output=True, timeout=10)
                self.assertEqual(p.returncode, 125)
                self.assertIn(b"invalid execution limit", p.stderr)
        p = subprocess.run([HOST, "--instruction-limit", "1", BUILD / "hello"],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (125, b""))
        self.assertIn(b"execution budget", p.stderr)
        exact = 1 + 260 * 130 + 4
        for limit, expected in ((exact - 1, 125), (exact, 42)):
            with self.subTest(limit=limit):
                p = subprocess.run([HOST, "--instruction-limit", str(limit), BUILD / "blockbudget"],
                                   capture_output=True, timeout=5)
                self.assertEqual(p.returncode, expected, p.stderr)
                if limit < exact:
                    self.assertIn(b"execution budget", p.stderr)
        # An unbroken guest loop must still reach the wall-clock limit.
        p = subprocess.run([HOST, "--timeout-ms", "30", "--instruction-limit",
                            "1000000000000", BUILD / "traps", "loop"], capture_output=True, timeout=5)
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"execution budget", p.stderr)

    def test_invalid_display(self):
        for spec in ("0x800", "10x-2", "800x600@", "30x40junk", "800x600@inf"):
            p = subprocess.run([HOST, "--display", spec, BUILD / "hello"],
                               capture_output=True, timeout=10)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"invalid display", p.stderr)

    def test_main(self):
        p = run("hello", "two words", "123")
        self.assertEqual((p.returncode, p.stdout, p.stderr),
                         (42, b"Hello from ARM64 iOS!\ntwo words\n123\n", b""))

    def test_fat_binary(self):
        binary = (BUILD / "hello").read_bytes()
        fat = struct.pack(">7I", 0xcafebabe, 1, 0x100000c, 0, 32, len(binary), 3) + bytes(4)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "fat"
            path.write_bytes(fat + binary)
            p = run(path, "中文")
            self.assertEqual((p.returncode, p.stdout, p.stderr),
                             (42, "Hello from ARM64 iOS!\n中文\n".encode(), b""))

    def test_vm_and_bsd(self):
        p = run("memory")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (17, b"AB", b"ok\n"))

    def test_anonymous_shared_mapping(self):
        p = run("anonshared")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"anon shared ok\n", b""))

    def test_descriptor_limit(self):
        p = run("limits")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"limits ok\n", b""))

    def test_memory_advice(self):
        p = run("advice")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"madvise ok\n", b""))

    def test_mach_vm(self):
        p = run("machvm")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"MVM", b""))
        p = run("machvm", "write")
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"UC_ERR_WRITE_PROT", p.stderr)
        self.assertNotIn(b"stop pc=", p.stderr)
        p = subprocess.run([HOST, "--trace", BUILD / "machvm", "write"], capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 125)
        self.assertRegex(p.stderr, rb"stop pc=[0-9a-f]+ lr=[0-9a-f]+ thread=1 sp=[0-9a-f]+ fp=[0-9a-f]+")
        self.assertIn(b"UC_ERR_WRITE_PROT", p.stderr)

    def test_lower_maximum_protection(self):
        for case in ("large", "mixed"):
            with self.subTest(case=case):
                p = run("machvm", case)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
        # CPU accesses check the actual backend mappings independently of
        # the permission checks used for guest syscalls.
        for case, error in (("tail", b"UC_ERR_WRITE_PROT"), ("second-run", b"UC_ERR_WRITE_PROT"),
                            ("no-access", b"UC_ERR_READ_PROT"), ("guard", b"UC_ERR_READ_PROT")):
            with self.subTest(case=case):
                p = run("machvm", case)
                self.assertEqual(p.returncode, 125)
                self.assertIn(error, p.stderr)

    def test_memory_entry_snapshots(self):
        p = run("mementry")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_remap(self):
        p = run("remap")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_executable_remap(self):
        p = run("remap", "x")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_mach_ports(self):
        p = run("ports")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"ipc ok\n", b""))
        for name in ("rights", "ool", "notifications", "machwait", "portset", "mktimer", "portattrs"):
            with self.subTest(name=name):
                p = run(name)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_work_interval(self):
        p = run("workinterval")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_initial_thread_retirement(self):
        p = run("semawait", "retire")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"continued\n", b""))

    def test_workqueue(self):
        for name in ("workqueue", "machevent", "ulock", "psynch", "semawait", "timer", "wlsync"):
            with self.subTest(name=name):
                p = run(name)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_services(self):
        p = run("services")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
        p = subprocess.run([HOST, "--trace", BUILD / "services", "abort"],
                           capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"abort_with_payload", p.stderr)
        self.assertIn(b"probe reason", p.stderr)

    def test_commpages_time_and_tls(self):
        p = run("environment")
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        for arg in ("dynamic", "readonly"):
            p = run("environment", arg)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"UC_ERR_WRITE_PROT", p.stderr)

    def test_sysctl(self):
        p = run("sysctl")
        self.assertEqual((p.returncode, p.stderr), (0, b""))

    def test_dyld_kernel_arguments(self):
        def sample():
            p = subprocess.run([HOST, "--dyld", BUILD / "linker-probe", BUILD / "bootstrap"],
                               capture_output=True, timeout=10)
            self.assertEqual((p.returncode, p.stderr), (0, b""))
            self.assertEqual(len(p.stdout), 256)
            return p.stdout
        self.assertNotEqual(sample(), sample())

    def test_task_dyld_info(self):
        p = subprocess.run([HOST, "--dyld", BUILD / "linker-probe", BUILD / "taskinfo"],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        expected = BUILD.parent / "third_party/idroid/tests/abi/expected/taskdyld.txt"
        rows = []
        for capacity, (kr, count, fmt) in enumerate(struct.iter_unpack("<III", p.stdout[:48]), start=3):
            row = f"capacity {capacity}: kr={kr}"
            if not kr:
                row += f" count={count}"
                if count >= 5:
                    row += f" format={fmt}"
            rows.append(row)
        status, restricted = struct.unpack_from("<II", p.stdout, 48)
        rows.extend([f"task_name_for_pid: kr={status}", f"name port: kr={restricted}"])
        rows.extend(p.stdout[56:].decode("ascii").splitlines())
        self.assertEqual(rows, expected.read_text().splitlines())

    def test_dylinker_startup(self):
        def launch(linker):
            return subprocess.run([HOST, "--dyld", linker, BUILD / "hello", "via stack"],
                                  capture_output=True, timeout=10)

        p = launch(BUILD / "linker-probe")
        self.assertEqual((p.returncode, p.stdout, p.stderr),
                         (42, b"Hello from ARM64 iOS!\nvia stack\n", b""))
        p = launch(BUILD / "hello")
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"MH_DYLINKER", p.stderr)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "bad-linker"
            bad = bytearray((BUILD / "linker-probe").read_bytes())
            struct.pack_into("<I", bad, 32 + 152 + 12, 0)
            path.write_bytes(bad)
            p = launch(path)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"ARM_THREAD_STATE64", p.stderr)

    def test_faults(self):
        for image, arg, error in [
            ("memory", "protect", b"UC_ERR_WRITE_PROT"),
            ("memory", "unmap", b"UC_ERR_READ_UNMAPPED"),
            ("traps", "svc", b"expected Darwin"),
            ("traps", "loop", b"execution budget"),
        ]:
            with self.subTest(arg=arg):
                p = run(image, arg)
                self.assertEqual(p.returncode, 125)
                self.assertIn(error, p.stderr)

    def test_loader(self):
        image = (BUILD / "hello").read_bytes()
        pos = 32
        segments = []
        commands = {}
        for _ in range(struct.unpack_from("<I", image, 16)[0]):
            cmd, size = struct.unpack_from("<II", image, pos)
            if cmd == 0x19:
                segments.append(pos)
            commands[cmd] = pos
            pos += size
        text, data = segments[1:3]
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "invalid"
            for offset, fmt, value, reason in [
                (0, "I", 0, b"thin ARM64"),
                (4, "I", 7, b"thin ARM64"),
                (20, "I", 0xffffffff, b"truncated command"),
                (36, "I", 0, b"load command"),
                (text + 40, "Q", 2**64 - 1, b"segment range"),
                (text + 60, "I", 7, b"protection"),
                (text + 72 + 40, "Q", 2**64 - 1, b"instruction section"),
                (data + 24, "Q", 0x100000000, b"overlapping"),
                (commands[0x80000028] + 8, "Q", 0x4000, b"entry outside"),
                (commands[0x80000022] + 20, "I", 1, b"dyld required"),
            ]:
                with self.subTest(offset=offset):
                    bad = bytearray(image)
                    struct.pack_into("<" + fmt, bad, offset, value)
                    path.write_bytes(bad)
                    p = run(path)
                    self.assertEqual(p.returncode, 125)
                    self.assertIn(reason, p.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    parser.add_argument("--host", type=Path, default=HOST)
    options, remaining = parser.parse_known_args()
    HOST = options.host.resolve()
    unittest.main(argv=[__file__, *remaining], verbosity=2)
