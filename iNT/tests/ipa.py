"""Package a freestanding ARM64 application, install updates and check isolation."""
import io
import json
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
sys.path.insert(0, str(ROOT))
from tools import ipa as launcher
from arm64e import FORMATS, authenticated_image

HOST = launcher.default_host()


class Launcher(unittest.TestCase):
    """Check the desktop launch command without building or opening a window."""

    def setUp(self):
        library = Path(self.enterContext(tempfile.TemporaryDirectory())) / "应用 数据"
        self.identifier = "org.iuwp.counter"
        self.cli = ["--library", str(library), "run"]
        home = launcher.location(library, self.identifier)
        home.mkdir(parents=True)
        record = dict(identifier=self.identifier, version="a" * 32, executable="计数器")
        (home / "current.json").write_text(json.dumps(record), encoding="utf-8")
        self.executable = home / record["version"] / record["executable"]
        self.paths = ["--home", home / "data", self.executable]
        self.start = self.enterContext(mock.patch("subprocess.run"))
        self.start.return_value.returncode = 42

    def test_library_does_not_inherit_ipc_grants(self):
        inherited = {"WSM_SESSION": "test-only", "IUWP_IPC_SERVICE": "org.test.listener",
                     "IUWP_IPC_SERVICES": "org.test.first,org.test.second", "KEEP_ME": "1"}
        self.start.return_value.returncode = 0
        with mock.patch.dict(os.environ, inherited):
            for window, stderr in ((False, sys.stderr), (True, None)):
                with self.subTest(window=window), mock.patch.object(sys, "stderr", stderr):
                    launcher.launch_host([HOST], self.identifier, window)
                    env = self.start.call_args.kwargs["env"]
                    self.assertNotIn("WSM_SESSION", env)
                    self.assertNotIn("IUWP_IPC_SERVICE", env)
                    self.assertNotIn("IUWP_IPC_SERVICES", env)
                    self.assertEqual(env["KEEP_ME"], "1")
                    self.assertTrue(inherited.items() <= os.environ.items())

    def test_native_window(self):
        for machine, executable in ((0x8664, "iuwp.exe"), (0xAA64, "iuwp-arm64.exe")):
            with self.subTest(machine=machine), mock.patch.object(launcher, "native_machine", return_value=machine):
                self.start.reset_mock()
                options = ["--window", "--reuse-window", "--display", "320x480@2"]
                code = launcher.main([*self.cli, *options, self.identifier, "--guest", "two words"])
                self.assertEqual(code, 42)
                self.start.assert_called_once_with([BUILD / executable, "--bundle-id", self.identifier,
                                                    *options, *self.paths, "--guest", "two words"])

    def test_reuse_requires_window(self):
        with mock.patch.object(sys, "stderr", io.StringIO()) as errors:
            self.assertEqual(launcher.main([*self.cli, "--reuse-window", self.identifier]), 125)
        self.assertIn("--reuse-window requires --window", errors.getvalue())
        self.start.assert_not_called()

    def test_network_modes(self):
        for mode in ("off", "loopback", "client"):
            with self.subTest(mode=mode):
                self.start.reset_mock()
                options = ["--window", "--network", mode]
                code = launcher.main([*self.cli, *options, self.identifier])
                self.assertEqual(code, 42)
                self.start.assert_called_once_with([HOST, "--bundle-id", self.identifier, *options, *self.paths])

    def test_network_guest_argument(self):
        launcher.main([*self.cli, self.identifier, "--network", "client"])
        self.start.assert_called_once_with([HOST, "--bundle-id", self.identifier, *self.paths, "--network", "client"])

    def test_invalid_network(self):
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            with self.assertRaises(SystemExit) as caught:
                launcher.main([*self.cli, "--network", "all", self.identifier])
            self.assertEqual(caught.exception.code, 2)
            self.assertIn("--network", errors.getvalue())
        with self.assertRaisesRegex(ValueError, "--network"):
            launcher.run(Path(self.cli[1]), self.identifier, [], None, network="all")
        self.start.assert_not_called()

    def test_manual_host_headless(self):
        host = Path("custom build") / "host.exe"
        options = ["--frame", "画面.bmp", "--wait-frames", "1", "--tap", "0.25,0.75",
                   "--swipe", "0.20,0.5,0.80,0.5", "--wait-frames", "3", "--swipe", ".8,.5,.2,.5",
                   "--tap", "0.75,0.25", "--wait-frames", "2"]
        with mock.patch.object(launcher, "native_machine") as detect:
            code = launcher.main([*self.cli, "--host", str(host), *options, self.identifier])
            detect.assert_not_called()
        self.assertEqual(code, 42)
        self.start.assert_called_once_with([host, "--bundle-id", self.identifier, *options, *self.paths])

    def test_tap_api(self):
        for tap in ("0.25,0.75", ["0.25,0.75"]):
            self.start.reset_mock()
            launcher.run(Path(self.cli[1]), self.identifier, [], None, host=HOST, frame="out.bmp", tap=tap)
            self.start.assert_called_once_with([HOST, "--bundle-id", self.identifier, "--frame", "out.bmp",
                                                "--tap", "0.25,0.75", *self.paths])

    def test_swipe_requires_frame(self):
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            result = launcher.main([*self.cli, "--swipe", ".2,.5,.8,.5", self.identifier])
            self.assertEqual(result, 125)
            self.assertIn("--swipe requires --frame", errors.getvalue())
            self.start.assert_not_called()

    def test_invalid_frame_wait(self):
        for count in ("0", "-1", "1.5", "4294967296", "1x"):
            with self.subTest(count=count), mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                with self.assertRaises(SystemExit):
                    launcher.main([*self.cli, "--frame", "out.bmp", "--wait-frames", count, self.identifier])
                self.assertIn("--wait-frames", errors.getvalue())
                self.start.assert_not_called()

    def test_window_conflicts(self):
        for option, value in (("--frame", "out.bmp"), ("--tap", "0.5,0.5"), ("--wait-frames", "1"),
                              ("--swipe", ".2,.5,.8,.5"),
                              ("--type-text", "example"),
                              ("--key", "copy"), ("--pick-file", "sample.txt")):
            with self.subTest(option=option), mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                with self.assertRaises(SystemExit) as caught:
                    launcher.main([*self.cli, "--window", option, value, self.identifier])
                self.assertEqual(caught.exception.code, 2)
                self.assertIn("--window cannot be combined", errors.getvalue())
                self.start.assert_not_called()

    def test_picker_arguments(self):
        for options in (["--window", "--cancel-picker"],
                        ["--pick-file", "sample.txt", "--cancel-picker"]):
            with self.subTest(options=options), mock.patch("sys.stderr", new_callable=io.StringIO):
                with self.assertRaises(SystemExit) as caught:
                    launcher.main([*self.cli, *options, self.identifier])
                self.assertEqual(caught.exception.code, 2)
                self.start.assert_not_called()

    def test_window_without_console(self):
        def fail(command, *, creationflags, stderr):
            self.assertEqual(creationflags, subprocess.CREATE_NO_WINDOW)
            stderr.write(b"host failed\n")
            return subprocess.CompletedProcess(command, 125)

        self.start.side_effect = fail
        with mock.patch("sys.stderr", None), mock.patch.object(launcher, "show_error") as report:
            options = [*self.cli, "--window", "--host", "test.exe"]
            self.assertEqual(launcher.main([*options, self.identifier]), 125)
            self.assertIn("host failed", report.call_args.args[0])
            report.reset_mock()
            self.assertEqual(launcher.main([*options, "org.iuwp.missing"]), 125)
            report.assert_called_once()
            self.start.assert_called_once()

    def test_uikit_requires_sysroot_and_output(self):
        for options in (["--window"], ["--display", "320x480", "--frame", "out.bmp"],
                        ["--sysroot", "ios"], ["--sysroot", "ios", "--display", "320x480"],
                        ["--sysroot", "ios", "--frame", "out.bmp"]):
            with self.subTest(options=options), mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                with self.assertRaises(SystemExit) as caught:
                    launcher.main([*self.cli, "--uikit", *options, self.identifier])
                self.assertEqual(caught.exception.code, 2)
                self.assertIn("--uikit requires", errors.getvalue())
                self.start.assert_not_called()

    def prepare_uikit(self):
        # Keep the launcher tests independent of the guest toolchain and build directory.
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(mock.patch.object(launcher, "ROOT", root))
        bridge = root / "build/Runtime/iUWPUIKit.dylib"
        bridge.parent.mkdir(parents=True)
        bridge.write_bytes(b"runtime fixture")
        self.executable.parent.mkdir()
        self.executable.write_bytes(b"app fixture")
        self.cli.extend(["--host", "test.exe", "--uikit", "--sysroot", "ios"])
        return self.executable.with_name("Info.plist")

    def test_close_after_frame(self):
        from catalog import executable
        cli = self.cli.copy()
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        # An imported presenter symbol still needs the local UIKit runtime.
        self.executable.write_bytes(executable(kind=1))
        capture = ["--sysroot", "ios", "--display", "320x480", "--frame", "画面.bmp"]
        flag = "--close-after-frame"
        for mode in ("--uikit", "--auto-uikit"):
            for options in ([], [flag], [flag, flag]):
                with self.subTest(mode=mode, options=options):
                    self.start.reset_mock()
                    code = launcher.main([*cli, mode, *capture, *options, self.identifier, "--guest"])
                    self.assertEqual(code, 42)
                    self.start.assert_called_once()
                    command = self.start.call_args.args[0]
                    self.assertIn("--uikit-runtime", command)
                    self.assertEqual(command[-2:], [self.executable, "--guest"])
                    self.assertEqual(command.count(flag), int(bool(options)))

    def test_close_after_frame_requires_uikit_capture(self):
        from catalog import executable
        cli = self.cli.copy()
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        # This version defines its own presenter, so --auto-uikit skips UIKit.
        self.executable.write_bytes(executable())
        system = ["--sysroot", "ios"]
        display = ["--display", "320x480"]
        frame = ["--frame", "out.bmp"]
        for options in (["--uikit", *system, *display], ["--uikit", *system, *frame],
                        ["--uikit", *display, *frame], ["--uikit", *system, "--window"],
                        ["--uikit", *system, *display, *frame, "--window"],
                        [*system, *display, *frame], ["--auto-uikit", *system, *display, *frame]):
            with self.subTest(options=options), mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                try:
                    code = launcher.main([*cli, *options, "--close-after-frame", self.identifier])
                except SystemExit as error:
                    code = error.code
                self.assertIn(code, (2, 125))
                self.assertNotIn("unrecognized arguments", errors.getvalue())
                self.start.assert_not_called()

    def test_local_pasteboard_opt_in(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        args = [*self.cli, "--local-pasteboard", "--window", self.identifier]
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            self.assertEqual(launcher.main(args), 125)
            self.assertIn("missing local pasteboard runtime", errors.getvalue())
            self.start.assert_not_called()
        service = launcher.ROOT / "build/Runtime/iUWPPasteboard.dylib"
        service.write_bytes(b"local service")
        for visual in (True, False):
            def inspect(command):
                self.assertIn("--local-pasteboard", command)
                runtime = command[command.index("--uikit-runtime") + 1]
                self.assertEqual((runtime / service.name).read_bytes(), b"local service")
                self.assertEqual((runtime / "iUWPUIKit.dylib").exists(), visual)
                self.assertEqual((runtime / "Application.plist").exists(), visual)
                return subprocess.CompletedProcess(command, 0)
            self.start.side_effect = inspect
            self.assertEqual(launcher.main(args if visual else [a for a in args if a not in ("--uikit", "--window")]), 0)
            command = self.start.call_args.args[0]
            self.assertFalse(command[command.index("--uikit-runtime") + 1].exists())

    def test_pasteboard_transfer_keys(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        (launcher.ROOT / "build/Runtime/iUWPPasteboard.dylib").write_bytes(b"local service")
        frame = ["--display", "360x480", "--frame", "out.bmp"]
        for key in ("export-pasteboard", "import-pasteboard"):
            with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                self.assertEqual(launcher.main([*self.cli, *frame, "--key", key, self.identifier]), 125)
                self.assertIn(f"--key {key} requires --local-pasteboard", errors.getvalue())
        self.start.assert_not_called()
        steps = ["--key", "export-pasteboard", "--tap", ".2,.3", "--key", "import-pasteboard"]
        self.assertEqual(launcher.main([*self.cli, *frame, *steps, "--local-pasteboard", self.identifier]), 42)
        self.start.assert_called_once_with([Path("test.exe"), "--bundle-id", self.identifier,
                                            "--local-pasteboard", *frame, *steps, "--sysroot", Path("ios"),
                                            "--uikit-runtime", mock.ANY, *self.paths])

    def test_ordered_keyboard_and_pointer_input(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        options = ["--display", "390x844", "--frame", "画面.bmp",
                   "--tap", ".2,.3", "--key", "select-all", "--type-text", "示例 🙂",
                   "--key", "copy", "--wait-frames", "2", "--swipe", ".2,.7,.2,.3",
                   "--tap", ".3,.5", "--type-text", "http://127.0.0.1:4567",
                   "--key", "enter", "--wait-frames", "1", "--tap", ".9,.1",
                   "--type-text", "0.5,0.5", "--key", "paste"]
        guest_args = ["--type-text", "guest argument", "--key", "enter"]
        code = launcher.main([*self.cli, *options, self.identifier, *guest_args])
        self.assertEqual(code, 42)
        self.start.assert_called_once_with([Path("test.exe"), "--bundle-id", self.identifier,
                                            *options, "--sysroot", Path("ios"), "--uikit-runtime",
                                            mock.ANY, *self.paths, *guest_args])

    def test_ordered_picker_replies(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        options = ["--display", "360x780", "--frame", "photo.bmp",
                   "--tap", ".5,.25", "--wait-picker", "--tap", ".5,.75", "--wait-picker"]
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            self.assertEqual(launcher.main([*self.cli, *options, self.identifier]), 125)
            self.assertIn("--wait-picker requires", errors.getvalue())
        self.start.assert_not_called()
        self.assertEqual(launcher.main([*self.cli, *options, "--cancel-picker", self.identifier]), 42)
        self.start.assert_called_once_with([Path("test.exe"), "--bundle-id", self.identifier,
                                            *options, "--cancel-picker", "--sysroot", Path("ios"),
                                            "--uikit-runtime", mock.ANY, *self.paths])

    def test_picker_selection(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        options = ["--display", "360x780", "--frame", "import.bmp", "--tap", ".5,.25"]
        files = ["--pick-file", "z/中文.txt", "--pick-file", "a/中文.txt"]
        self.assertEqual(launcher.main([*self.cli, *options, *files, self.identifier]), 42)
        self.start.assert_called_once_with([Path("test.exe"), "--bundle-id", self.identifier, *options,
                                            "--pick-file", Path(files[1]), "--pick-file", Path(files[3]),
                                            "--sysroot", Path("ios"), "--uikit-runtime", mock.ANY, *self.paths])
        self.start.reset_mock()
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            self.assertEqual(launcher.main([*self.cli, *options, *(files[:2] * 17), self.identifier]), 125)
            self.assertIn("up to 16 --pick-file", errors.getvalue())
        self.start.assert_not_called()
        launcher.run(Path(self.cli[1]), self.identifier, [], None, sysroot=Path("ios"), host=HOST,
                     uikit=True, display="360x780", frame="import.bmp", pick_file=Path("中文.txt"))
        self.start.assert_called_once_with([HOST, "--bundle-id", self.identifier, *options[:4],
                                            "--pick-file", Path("中文.txt"), "--sysroot", Path("ios"),
                                            "--uikit-runtime", mock.ANY, *self.paths])

    def test_legacy_text_and_keys_api(self):
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        launcher.run(Path(self.cli[1]), self.identifier, [], None, sysroot=Path("ios"), host=HOST,
                     uikit=True, display="320x480", frame="out.bmp", tap="0.25,0.75",
                     type_text="example", keys=("select-all", "copy"))
        self.start.assert_called_once_with([HOST, "--bundle-id", self.identifier,
                                            "--display", "320x480", "--frame", "out.bmp",
                                            "--tap", "0.25,0.75", "--type-text", "example",
                                            "--key", "select-all", "--key", "copy",
                                            "--sysroot", Path("ios"), "--uikit-runtime", mock.ANY, *self.paths])

    def test_invalid_script_input(self):
        for options in (["--type-text", "hi"], ["--key", "enter"]):
            with self.subTest(options=options), mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                code = launcher.main([*self.cli, "--frame", "out.bmp", *options, self.identifier])
                self.assertEqual(code, 125)
                self.assertIn(f"{options[0]} requires", errors.getvalue())
        self.prepare_uikit().write_bytes(plistlib.dumps({}))
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
            code = launcher.main([*self.cli, "--display", "320x480", "--frame", "out.bmp",
                                  "--type-text", "", "--tap", ".2,.4", "--type-text", "ok", self.identifier])
            self.assertEqual(code, 125)
            self.assertIn("--type-text requires nonempty text", errors.getvalue())
        self.start.assert_not_called()

    def test_uikit_private_runtime(self):
        plist = self.prepare_uikit()
        scene = dict(UISceneConfigurationName="主窗口", UISceneDelegateClassName="App.SceneDelegate")
        manifest = dict(UISceneConfigurations={"UIWindowSceneSessionRoleApplication": [scene]})
        for fmt in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            for custom in (False, True):
                with self.subTest(fmt=fmt, custom=custom):
                    info = dict(CFBundleIdentifier=self.identifier, CFBundleExecutable=self.executable.name,
                                UIApplicationSceneManifest=manifest)
                    if custom:
                        info["NSPrincipalClass"] = "App.CustomApplication"
                    original = plistlib.dumps(info, fmt=fmt)
                    plist.write_bytes(original)
                    options = ["--window"] if custom else ["--display", "320x480", "--frame", "out.bmp",
                                                            "--tap", "0.25,0.5", "--tap", "0.75,0.2",
                                                            "--type-text", "示例🙂",
                                                            "--key", "select-all", "--key", "copy", "--key", "paste"]

                    def inspect(command):
                        runtime = command[command.index("--uikit-runtime") + 1]
                        self.assertEqual(command, [Path("test.exe"), "--bundle-id", self.identifier, *options,
                                                   "--sysroot", Path("ios"), "--uikit-runtime", runtime,
                                                   *self.paths, "--guest-flag"])
                        self.assertEqual((runtime / "iUWPUIKit.dylib").read_bytes(), b"runtime fixture")
                        overlay = runtime / "Application.plist"
                        if custom:
                            self.assertFalse(overlay.exists())
                        else:
                            data = overlay.read_bytes()
                            expected = dict(info, NSPrincipalClass="IUWPLocalApplication")
                            self.assertEqual(plistlib.loads(data, fmt=fmt), expected)
                        self.assertEqual(plist.read_bytes(), original)
                        return subprocess.CompletedProcess(command, 0)

                    self.start.side_effect = inspect
                    self.assertEqual(launcher.main([*self.cli, *options, self.identifier, "--guest-flag"]), 0)
                    command = self.start.call_args.args[0]
                    self.assertFalse(command[command.index("--uikit-runtime") + 1].exists())
                    self.assertEqual(plist.read_bytes(), original)
                    self.assertEqual(self.executable.read_bytes(), b"app fixture")

    def test_uikit_failure_cleanup(self):
        plist = self.prepare_uikit()
        for failure in ("invalid plist", "missing host", "nonzero exit"):
            with (self.subTest(failure=failure), mock.patch("sys.stderr", new_callable=io.StringIO),
                  mock.patch.object(launcher, "stage_uikit", wraps=launcher.stage_uikit) as stage):
                original = b"invalid plist" if failure == "invalid plist" else plistlib.dumps({})
                plist.write_bytes(original)
                self.start.reset_mock(side_effect=True)
                if failure == "missing host":
                    self.start.side_effect = OSError("host unavailable")
                code = launcher.main([*self.cli, "--window", self.identifier])
                self.assertEqual(code, 42 if failure == "nonzero exit" else 125)
                self.assertEqual(self.start.call_count, 0 if failure == "invalid plist" else 1)
                self.assertFalse(stage.call_args.args[1].exists())
                self.assertEqual(plist.read_bytes(), original)
                self.assertEqual(self.executable.read_bytes(), b"app fixture")


def package(path, identifier="org.iuwp.counter", title="启动次数 ", image=None, extra=None, xml=False, library=None):
    if image is None:
        image = (BUILD / "storage").read_bytes()
    info = dict(CFBundleExecutable="计数器", CFBundleIdentifier=identifier, CFBundleVersion="1")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        prefix = "Payload/Counter.app/"
        archive.writestr(prefix + "Info.plist", plistlib.dumps(
            info, fmt=plistlib.FMT_XML if xml else plistlib.FMT_BINARY))
        archive.writestr(prefix + "计数器", image)
        archive.writestr(prefix + "title.txt", title.encode())
        if library is not None:
            archive.writestr(prefix + "Frameworks/libadd.dylib", library)
        if extra:
            archive.writestr(prefix + extra, b"extra")


class Installation(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.library = Path(self.tmp.name) / "应用 数据"
        self.ipa = Path(self.tmp.name) / "demo.ipa"

    def invoke(self, *args, code=0, reason=None):
        result = subprocess.run([sys.executable, ROOT / "tools/ipa.py", "--library", self.library, *args],
                                capture_output=True, timeout=20)
        self.assertEqual(result.returncode, code, (result.stdout, result.stderr))
        self.assertNotIn(b"Traceback", result.stderr)
        if reason:
            self.assertIn(reason, result.stderr)
        return result.stdout

    def test_installed_app_spawns_own_helper(self):
        identifier = "org.iuwp.spawn"
        probe = (BUILD / "spawn").read_bytes()
        package(self.ipa, identifier=identifier, image=probe)
        with zipfile.ZipFile(self.ipa, "a", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("Payload/Counter.app/Helpers/app-child", probe)
            archive.writestr("Payload/Counter.app/PlugIns/Other.appex/other", probe)
        self.invoke("install", self.ipa)
        home = launcher.location(self.library, identifier)
        record, bundle = launcher.installation(home, identifier)
        self.assertEqual(set(record["spawn_helpers"]), {"Helpers/app-child"})
        (bundle / "after-install").write_bytes(probe)
        other_id = "org.iuwp.other-spawn"
        other_ipa = self.ipa.with_name("other.ipa")
        package(other_ipa, identifier=other_id, image=probe)
        self.invoke("install", other_ipa)
        other_record, other_bundle = launcher.installation(launcher.location(self.library, other_id), other_id)
        other_executable = other_bundle / other_record["executable"]

        def launch(mode):
            return subprocess.run([sys.executable, ROOT / "tools/ipa.py", "--library", self.library,
                                   "run", "--trace", "--network", "off", identifier, mode, other_executable],
                                  capture_output=True, timeout=15)

        good = launch("--app-parent")
        self.assertEqual(good.returncode, 0, good.stderr)
        pids = re.findall(rb" pid=(\d+) host-pid=(\d+) suspended=0 app-parent-host-pid=(\d+)", good.stderr)
        self.assertEqual(len(pids), 1, good.stderr)
        self.assertNotEqual(pids[0][1], pids[0][2])
        self.assertEqual((home / "data/tmp/spawn-reply").read_bytes(), b"b")
        helper = bundle / "Helpers/app-child"
        helper.write_bytes(helper.read_bytes() + b"x")
        denied = launch("--app-tamper")
        self.assertEqual(denied.returncode, 0, denied.stderr)
        self.assertIn(b"invalid-installed-helper", denied.stderr)
        self.assertNotIn(b" host-pid=", denied.stderr)

    def test_data_directories(self):
        identifier = "org.iuwp.upgrade"
        package(self.ipa, identifier)
        self.invoke("install", self.ipa)
        data = launcher.location(self.library, identifier) / "data"
        children = [data / "Library" / name for name in
                    ("Application Support", "Caches", "Preferences", "SharedResources")]
        for folder in [data / "Documents", data / "tmp", *children]:
            self.assertTrue(folder.is_dir(), folder)

        # Simulate an older install. Listing is read-only, running repairs
        # missing directories, and later updates retain application data.
        for folder in children:
            folder.rmdir()
        saved = data / "Documents" / "existing.bin"
        saved.write_bytes(b"saved")
        self.invoke("list")
        self.assertTrue(all(not folder.exists() for folder in children))
        self.invoke("run", identifier)
        self.assertTrue(all(folder.is_dir() for folder in children))
        store = data / "Library/Application Support/state.bin"
        store.write_bytes(b"existing state")
        (data / "Library/Caches").rmdir()
        self.invoke("install", self.ipa)
        self.assertTrue(all(folder.is_dir() for folder in children))
        self.assertEqual(saved.read_bytes(), b"saved")
        self.assertEqual(store.read_bytes(), b"existing state")

    def test_data_directory_conflict(self):
        identifier = "org.iuwp.conflict"
        package(self.ipa, identifier)
        self.invoke("install", self.ipa)
        home = launcher.location(self.library, identifier)
        before = (home / "current.json").read_bytes()
        conflict = home / "data/Library/Preferences"
        conflict.rmdir()
        conflict.write_bytes(b"keep me")
        self.invoke("run", identifier, code=125, reason=b"expected a directory")
        self.invoke("install", self.ipa, code=125, reason=b"expected a directory")
        self.assertEqual((home / "current.json").read_bytes(), before)
        self.assertEqual(conflict.read_bytes(), b"keep me")

    def test_data_directory_symlink(self):
        identifier = "org.iuwp.symlink"
        package(self.ipa, identifier)
        home = launcher.location(self.library, identifier)
        data = home / "data"
        data.mkdir(parents=True)
        outside = self.library.parent / "outside"
        outside.mkdir()
        try:
            (data / "Library").symlink_to(outside, target_is_directory=True)
        except OSError as error:
            if error.winerror != 1314:  # ERROR_PRIVILEGE_NOT_HELD
                raise
            self.skipTest(str(error))
        self.invoke("install", self.ipa, code=125, reason=b"unexpected link")
        self.assertFalse((home / "current.json").exists())
        self.assertEqual(list(outside.iterdir()), [])

    def test_data_directory_junctions(self):
        import _winapi
        identifier = "org.iuwp.link"
        package(self.ipa, identifier)
        self.invoke("install", self.ipa)
        home = launcher.location(self.library, identifier)
        before = (home / "current.json").read_bytes()
        outside = self.library.parent / "outside"
        outside.mkdir()
        original = home / "original"
        for name in ("data", "data/Library", "data/Library/Application Support", "data/tmp"):
            with self.subTest(name=name):
                link = home / name
                link.rename(original)
                _winapi.CreateJunction(str(outside), str(link))
                try:
                    self.invoke("run", identifier, code=125, reason=b"unexpected link")
                    self.invoke("install", self.ipa, code=125, reason=b"unexpected link")
                    self.assertEqual((home / "current.json").read_bytes(), before)
                    self.assertEqual(list(outside.iterdir()), [])
                finally:
                    link.rmdir()
                    original.rename(link)

        # Reject a redirected ancestor before creating a new library under it.
        parent = self.library.parent / "redirect"
        _winapi.CreateJunction(str(outside), str(parent))
        self.library = parent / "missing"
        self.invoke("install", self.ipa, code=125, reason=b"unexpected link")
        self.assertEqual(list(outside.iterdir()), [])

    def test_bundle_hardlink(self):
        # A separate installation's data must not become readable via a
        # read-only bundle entry. The storage guest checks access before read.
        package(self.ipa)
        self.invoke("install", self.ipa)
        home = launcher.location(self.library, "org.iuwp.counter")
        record, bundle = launcher.installation(home)
        title = bundle / "title.txt"
        other = Path(self.tmp.name) / "other.txt"
        other.write_bytes(b"private")
        title.unlink()
        title.hardlink_to(other)
        cmd = [HOST, "--home", home / "data", bundle / record["executable"]]
        denied = subprocess.run(cmd, capture_output=True, timeout=10)
        self.assertEqual((denied.returncode, denied.stdout), (15, b""), denied.stderr)
        title.unlink()
        title.write_bytes(b"public ")
        allowed = subprocess.run(cmd, capture_output=True, timeout=10)
        self.assertEqual((allowed.returncode, allowed.stdout), (0, b"public 1\n"), allowed.stderr)

    def test_mounted_image_links(self):
        import _winapi
        package(self.ipa, image=(BUILD / "import").read_bytes(),
                library=(BUILD / "libadd.dylib").read_bytes())
        self.invoke("install", self.ipa)
        home = launcher.location(self.library, "org.iuwp.counter")
        record, bundle = launcher.installation(home)
        exe = bundle / record["executable"]
        cmd = [HOST, "--home", home / "data", exe]

        def run(args, code, reason=b""):
            result = subprocess.run(args, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, code, result.stderr)
            self.assertIn(reason, result.stderr)

        run(cmd, 56)
        for file, reason in ((exe, b"invalid mounted image"),
                             (bundle / "Frameworks/libadd.dylib", b"unavailable library")):
            alias = Path(self.tmp.name) / "outside"
            alias.hardlink_to(file)
            try:
                run(cmd, 125, reason)
            finally:
                alias.unlink()
        real = bundle / "Original"
        frameworks = bundle / "Frameworks"
        frameworks.rename(real)
        _winapi.CreateJunction(str(real), str(frameworks))
        try:
            run(cmd, 125, b"unavailable library")
        finally:
            frameworks.rmdir()
            real.rename(frameworks)
        run(cmd, 56)
        # The runtime must reject the link before parsing or signing it.
        runtime = home / "Runtime"
        runtime.mkdir()
        (runtime / "iUWPUIKit.dylib").hardlink_to(exe)
        run([HOST, "--home", home / "data", "--sysroot", self.tmp.name, "--bundle-id", "org.iuwp.counter",
             "--uikit-runtime", runtime, "--display", "320x480", "--frame", home / "screen.bmp",
             BUILD / "system"], 125, b"invalid mounted image")

    def test_update(self):
        for identifier in ("org.iuwp.one", "org.iuwp.two"):
            package(self.ipa, identifier)
            self.invoke("install", self.ipa)
            for expected in (1, 2):
                self.assertEqual(self.invoke("run", identifier), f"启动次数 {expected}\n".encode())
        binary = (BUILD / "storage").read_bytes()
        fat = struct.pack(">7I", 0xcafebabe, 1, 0x100000c, 0, 28, len(binary), 0) + binary
        package(self.ipa, "org.iuwp.one", "updated ", fat, xml=True)
        self.invoke("install", self.ipa)
        self.assertEqual(self.invoke("run", "org.iuwp.one"), b"updated 3\n")
        self.assertEqual(self.invoke("run", "org.iuwp.two"), "启动次数 3\n".encode())
        self.assertEqual(self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.one"),
                         b"updated 4\n")

    def test_uninstall_keeps_private_archive(self):
        import _winapi

        first, second = "org.iuwp.one", "org.iuwp.two"
        for identifier in (first, second):
            package(self.ipa, identifier)
            self.invoke("install", self.ipa)
            self.assertEqual(self.invoke("run", identifier), "启动次数 1\n".encode())
        home = launcher.location(self.library, first)
        original = home / "data/Documents/文档.txt"
        original.write_bytes(b"private document")
        with launcher.hold_installation(home):
            self.invoke("uninstall", first, code=125, reason=b"close the app")
            self.assertTrue(original.exists())
        archive = Path(json.loads(self.invoke("uninstall", first)))
        self.assertEqual(archive.parent, self.library)
        self.assertEqual((archive / original.relative_to(home)).read_bytes(), b"private document")
        self.assertFalse(home.exists())
        self.assertEqual([app["identifier"] for app in json.loads(self.invoke("list"))["apps"]], [second])
        self.invoke("run", first, code=125)
        self.assertEqual(self.invoke("run", second), "启动次数 2\n".encode())

        _winapi.CreateJunction(str(archive), str(home))
        try:
            self.invoke("uninstall", first, code=125, reason=b"regular installation directory")
            self.assertTrue(original.exists())
        finally:
            home.rmdir()
        archive.rename(home)
        self.assertEqual(self.invoke("run", first), "启动次数 2\n".encode())

    def test_failed_update(self):
        package(self.ipa)
        self.invoke("install", self.ipa)
        for path in ["../outside", "TITLE.txt", "C:drive", "CON", "x\\..\\outside"]:
            with self.subTest(path=path):
                package(self.ipa, extra=path)
                # Windows zipfile converts backslashes before the upstream path check.
                self.invoke("install", self.ipa, code=1 if ".." in path else 125)
        encrypted = struct.pack("<8I6I", 0xfeedfacf, 0x100000c, 0, 2, 1, 24, 0, 0,
                                0x2c, 24, 0, 0, 1, 0)
        package(self.ipa, image=encrypted)
        self.invoke("install", self.ipa, code=2)
        self.assertEqual(self.invoke("run", "org.iuwp.counter"), "启动次数 1\n".encode())

    def test_initializers(self):
        package(self.ipa, image=(BUILD / "start").read_bytes(),
                library=(BUILD / "libinit.dylib").read_bytes())
        self.invoke("install", self.ipa)
        # Library sets 7, executable computes 1+2+7, then main adds 3+7.
        self.invoke("run", "org.iuwp.counter", code=20)

    def test_chained_pointers(self):
        image = bytearray((BUILD / "chain").read_bytes())
        library = (BUILD / "libadd.dylib").read_bytes()
        package(self.ipa, image=image, library=library)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", "a", "b", code=58)
        pos = 32
        for _ in range(struct.unpack_from("<I", image, 16)[0]):
            cmd, size = struct.unpack_from("<II", image, pos)
            if cmd == 0x19 and image[pos + 8:pos + 15] == b"__DATA\0":
                data, = struct.unpack_from("<Q", image, pos + 40)
                break
            pos += size
        else:
            self.fail("no data segment")
        # Advance to the final four bytes of a 16 KiB page. An 8-byte fixup must fail.
        raw, = struct.unpack_from("<Q", image, data)
        struct.pack_into("<Q", image, data, raw | (0xfff << 51))
        package(self.ipa, image=image, library=library)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=125, reason=b"chained fixup exceeds page")

    def test_authenticated_call(self):
        library = (BUILD / "libadd.dylib").read_bytes()
        for pointer_format in FORMATS:
            with self.subTest(pointer_format=pointer_format):
                package(self.ipa, image=authenticated_image(pointer_format), library=library)
                self.invoke("install", self.ipa)
                self.invoke("run", "org.iuwp.counter", code=56)

    def test_apple_file_identity(self):
        package(self.ipa, image=(BUILD / "bootstrap").read_bytes())
        self.invoke("install", self.ipa)
        data = self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.counter")
        self.assertEqual(len(data), 256)

    def test_guest_file_mapping(self):
        package(self.ipa, image=(BUILD / "filemap").read_bytes(),
                library=(BUILD / "libadd.dylib").read_bytes())
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=42)
        self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.counter", code=42)

    def test_guest_directory_entries(self):
        package(self.ipa, image=(BUILD / "direntries").read_bytes(),
                library=(BUILD / "libadd.dylib").read_bytes())
        self.invoke("install", self.ipa)
        self.assertEqual(self.invoke("run", "org.iuwp.counter"), b"")

    def test_embedded_dylib(self):
        image = (BUILD / "import").read_bytes()
        library = (BUILD / "libadd.dylib").read_bytes()
        # FAT64 wrapper around the library exercises the ioswine slice selector.
        fat = struct.pack(">IIIIQQII", 0xcafebabf, 1, 0x100000c, 0, 40, len(library), 3, 0) + library
        package(self.ipa, image=image, library=fat)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=56)
        self.invoke("run", "org.iuwp.counter", "a", "b", code=58)
        broken = bytearray(image)
        pos = 32
        for _ in range(struct.unpack_from("<I", image, 16)[0]):
            cmd, size = struct.unpack_from("<II", image, pos)
            if cmd == 0x80000022:
                start, length = struct.unpack_from("<II", image, pos + 16)
                broken[start:start + length] = b"\x72" + b"\x80" * (length - 1)
                break
            pos += size
        else:
            self.fail("guest has no classic bind stream")
        for source, lib, reason in [
            (image, None, b"unavailable library"),
            (image.replace(b"_add\0", b"_sub\0"), library, b"missing export"),
            (image, fat[:40], b"invalid universal binary"),
            (broken, library, b"dyld LEB overflow"),
        ]:
            with self.subTest(reason=reason):
                package(self.ipa, image=source, library=lib)
                self.invoke("install", self.ipa)
                self.invoke("run", "org.iuwp.counter", code=125, reason=reason)


if __name__ == "__main__":
    package(BUILD / "counter.ipa")
    for sample, name, identifier, title in (
        ("system", "Runtime", "org.iuwp.runtime", "Objective-C"),
        ("views", "ViewProbe", "org.iuwp.views", "UIKit Views"),
        ("uikit", "UIKitProbe", "org.iuwp.uikit", "UIKit"),
    ):
        with zipfile.ZipFile(BUILD / f"{sample}.ipa", "w", zipfile.ZIP_DEFLATED) as archive:
            folder = f"Payload/{name}.app/"
            info = dict(CFBundleExecutable=name, CFBundleIdentifier=identifier, CFBundleName=name,
                        CFBundleDisplayName=title, CFBundleVersion="1", CFBundlePackageType="APPL",
                        CFBundleShortVersionString="1.0", LSRequiresIPhoneOS=True, UIDeviceFamily=[1, 2],
                        MinimumOSVersion="17.0")
            archive.writestr(folder + "Info.plist", plistlib.dumps(info, fmt=plistlib.FMT_BINARY))
            archive.write(BUILD / sample, folder + name)
    unittest.main(verbosity=2)
