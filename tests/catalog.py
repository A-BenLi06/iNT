"""Exercise the desktop library CLI using disposable, unlaunched ARM64 IPAs."""
import base64
from contextlib import contextmanager
import io
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
from threading import Barrier, Event
import unittest
from unittest import mock
import zipfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import ipa


def executable(kind=0x0f, symbol=b"_iuwp_submit_frame"):
    # One LC_SYMTAB, one nlist_64, then the string table.
    names = b"\0" + symbol + b"\0"
    header = struct.pack("<8I", 0xfeedfacf, 0x100000c, 0, 2, 1, 24, 0, 0)
    table = struct.pack("<6I", 2, 24, 56, 1, 72, len(names))
    entry = struct.pack("<IBBHQ", 1, kind, int(kind != 1), 0, 0x100000000)
    return header + table + entry + names


class Catalog(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.library = root / "应用 库"
        self.archive = root / "临时.ipa"

    def cli(self, *args, code=0):
        process = subprocess.run([sys.executable, "-B", ROOT / "tools/ipa.py", "--library", self.library,
                                  *args], capture_output=True, timeout=20)
        self.assertEqual(process.returncode, code, process.stderr)
        return process.stdout.decode("ascii").strip()

    def listing(self, *args):
        return json.loads(self.cli("list", *args))

    def package(self, identifier, files=None, **info):
        info.update(CFBundleExecutable="程序", CFBundleIdentifier=identifier)
        payload = {"Info.plist": plistlib.dumps(info, fmt=plistlib.FMT_BINARY), "程序": executable()}
        with zipfile.ZipFile(self.archive, "w") as archive:
            for filename, content in (payload | (files or {})).items():
                archive.writestr("Payload/Fixture.app/" + filename, content)

    def fixture(self, identifier, image=None, **fields):
        home = ipa.location(self.library, identifier)
        record = dict(identifier=identifier, executable="App", version="a" * 32)
        folder = home / record["version"]
        folder.mkdir(parents=True)
        (home / "data").mkdir()
        (home / "current.json").write_text(json.dumps(record), encoding="utf-8")
        fields.update(CFBundleIdentifier=identifier, CFBundleExecutable=record["executable"])
        (folder / "Info.plist").write_bytes(plistlib.dumps(fields))
        (folder / record["executable"]).write_bytes(image or executable())
        return folder

    def test_pasteboard_default_is_bound_to_one_app_version(self):
        first, second = "org.example.first", "org.example.second"
        for identifier in (first, second):
            self.package(identifier, {"程序": executable(kind=1)})
            self.cli("install", self.archive)
        home = ipa.location(self.library, first)
        version = ipa.installation(home)[0]["version"]
        marker = home / "data/Documents/keep"
        marker.write_bytes(b"persistent contents")
        self.cli("pasteboard-default", "--mode", "isolated", "--expected-version", version, first)
        apps = {a["identifier"]: a for a in self.listing()["apps"]}
        self.assertEqual(apps[first]["pasteboardDefault"], "isolated")
        self.assertIsNone(apps[second]["pasteboardDefault"])

        def starts_service(identifier, *overrides, visual=("--window",), denied=False):
            lifetime = mock.MagicMock()
            lifetime.__enter__.return_value = {}
            with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
                  mock.patch.object(ipa, "stage_uikit"),
                  mock.patch.object(ipa, "pasteboard_session", return_value=lifetime) as session,
                  mock.patch.object(ipa, "launch_host", return_value=0) as start,
                  mock.patch.object(sys, "stderr", io.StringIO()) as errors):
                status = ipa.main(["--library", str(self.library), "run", "--auto-uikit", *visual,
                                   "--sysroot", "ios", *overrides, identifier])
            if denied:
                self.assertEqual(status, 125)
                self.assertIn("requires --local-pasteboard or --isolated-pasteboard", errors.getvalue())
                start.assert_not_called()
                session.assert_not_called()
                return False
            self.assertEqual(status, 0)
            self.assertEqual(session.called, "--isolated-pasteboard" in start.call_args.args[0])
            self.assertEqual(lifetime.__enter__.call_count, int(session.called))
            self.assertEqual(lifetime.__exit__.call_count, int(session.called))
            return session.called

        capture = ("--display", "390x844", "--frame", "out.bmp", "--close-after-frame")
        transfer = (*capture, "--key", "import-pasteboard", "--key", "export-pasteboard")
        self.assertTrue(starts_service(first))
        self.assertFalse(starts_service(second))
        self.assertFalse(starts_service(first, "--no-pasteboard"))
        self.assertTrue(starts_service(first, visual=transfer))
        self.assertFalse(starts_service(first, visual=capture))
        starts_service(first, "--no-pasteboard", visual=transfer, denied=True)
        starts_service(first, "--host", "override.exe", visual=transfer, denied=True)
        starts_service(second, visual=transfer, denied=True)
        self.cli("pasteboard-default", "--mode", "off", first)
        self.assertFalse(starts_service(first))
        self.cli("pasteboard-default", "--mode", "isolated", first)
        self.package(first, {"程序": executable(kind=1)})
        self.cli("install", self.archive)
        self.cli("pasteboard-default", "--mode", "isolated", "--expected-version", version, first, code=125)
        self.assertFalse(starts_service(first))
        starts_service(first, visual=transfer, denied=True)
        self.assertEqual(marker.read_bytes(), b"persistent contents")

        # Reauthorizing an update cannot activate the earlier version's
        # catalog endpoint, even while the old launch still owns its grant.
        self.cli("pasteboard-default", "--mode", "isolated", first)
        with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
              mock.patch.object(ipa, "stage_uikit"),
              mock.patch.object(ipa, "launch_host") as start):
            with self.assertRaisesRegex(ValueError, "saved isolated pasteboard grant changed"):
                ipa.run(self.library, first, [], None, sysroot=Path("ios"), window=True, auto_uikit=True,
                        catalog_pasteboard=ipa.CatalogPasteboard(version, {}))
            start.assert_not_called()

    def test_pasteboard_catalog_waits_for_cancelled_apps_before_closing(self):
        launches = {"org.example.first": {}, "org.example.second": {}}
        versions = dict(zip(launches, ("a" * 32, "b" * 32)))
        running = Barrier(3)
        service_alive = Event()
        closed = []

        @contextmanager
        def catalog(_system, grants, _trace):
            service_alive.set()
            try:
                yield {identifier: ipa.CatalogPasteboard(version, {}) for identifier, version in grants.items()}, mock.Mock()
            finally:
                service_alive.clear()

        def application(_library, identifier, *_args, catalog_cancel, **_kwargs):
            running.wait(timeout=5)
            if not catalog_cancel.wait(timeout=5) or not service_alive.is_set():
                raise AssertionError("group service stopped before its application")
            closed.append(identifier)
            return 0

        def cancel(*_args, **_kwargs):
            running.wait(timeout=5)
            raise KeyboardInterrupt

        with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
              mock.patch.object(ipa, "check_library"),
              mock.patch.object(ipa, "isolated_pasteboard_version", side_effect=lambda _lib, key: versions[key]),
              mock.patch.object(ipa, "pasteboard_catalog", side_effect=catalog),
              mock.patch.object(ipa, "run", side_effect=application),
              mock.patch.object(ipa, "wait", side_effect=cancel)):
            with self.assertRaises(KeyboardInterrupt):
                ipa.run_pasteboard_group(self.library, Path("ios"), launches)
        self.assertCountEqual(closed, launches)
        self.assertFalse(service_alive.is_set())

    def test_shared_text_requires_exact_install_versions_and_uses_one_worker(self):
        first, second = "org.example.first", "org.example.second"
        versions = {first: "a" * 32, second: "b" * 32}
        launches = dict.fromkeys(versions, {})
        with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
              mock.patch.object(ipa, "check_library"),
              mock.patch.object(ipa, "isolated_pasteboard_version", side_effect=lambda _lib, key: versions[key]),
              mock.patch.object(ipa, "pasteboard_catalog") as catalog):
            with self.assertRaisesRegex(ValueError, "current installation versions"):
                ipa.run_pasteboard_group(self.library, Path("ios"), launches,
                                         shared_versions={first: "c" * 32, second: versions[second]})
            catalog.assert_not_called()

        worker = self.library / "worker"
        self.library.mkdir()
        worker.write_bytes(b"pasted fixture")
        commands = io.BytesIO()

        @contextmanager
        def daemon(command, _trace, catalog):
            manifest = json.loads(command[-1].read_text(encoding="ascii"))
            service, = manifest["services"]
            self.assertEqual(service["arguments"][-1], "--shared-text")
            self.assertEqual(manifest["clients"], [{"id": version, "services": [service["name"]]}
                                                   for version in versions.values()])
            self.assertTrue(catalog)
            endpoints = {version: f"{port}:{version}" for port, version in enumerate(versions.values(), 1000)}
            yield {}, json.dumps(endpoints).encode("ascii"), commands

        with (mock.patch.object(ipa, "pasteboard_components", return_value=(Path("sessiond"), worker)),
              mock.patch.object(ipa, "pasteboard_daemon", side_effect=daemon),
              ipa.pasteboard_catalog(Path("ios"), versions, False, shared_text=True) as (grants, revoke)):
            self.assertTrue(all(grant.shared_text for grant in grants.values()))
            self.assertEqual(grants[first].env["IUWP_IPC_SERVICE"], grants[second].env["IUWP_IPC_SERVICE"])
            self.assertNotEqual(grants[first].env["WSM_SESSION"], grants[second].env["WSM_SESSION"])
            revoke(first)
        self.assertEqual(commands.getvalue(), f"revoke {versions[first]}\n".encode("ascii"))

    def test_failed_pasteboard_launch_leaves_the_other_app_running(self):
        first, second = "org.example.first", "org.example.second"
        versions = {first: "a" * 32, second: "b" * 32}
        retired = []
        withdrew_first = Event()

        def retire(identifier):
            retired.append(identifier)
            if identifier == first:
                withdrew_first.set()

        @contextmanager
        def catalog(_system, grants, _trace):
            yield {identifier: ipa.CatalogPasteboard(version, {}) for identifier, version in grants.items()}, retire

        def application(_library, identifier, *_args, catalog_cancel, **_kwargs):
            if identifier == first:
                raise ValueError("fixture launch failed")
            self.assertTrue(withdrew_first.wait(timeout=5))
            self.assertFalse(catalog_cancel.is_set())
            return 0

        with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
              mock.patch.object(ipa, "check_library"),
              mock.patch.object(ipa, "isolated_pasteboard_version", side_effect=lambda _lib, key: versions[key]),
              mock.patch.object(ipa, "pasteboard_catalog", side_effect=catalog),
              mock.patch.object(ipa, "run", side_effect=application)):
            with self.assertRaisesRegex(ValueError, "fixture launch failed"):
                ipa.run_pasteboard_group(self.library, Path("ios"), dict.fromkeys(versions, {}))
        self.assertEqual(retired, [first, second])

    def test_pasteboard_catalog_rejects_invalid_response_before_launch(self):
        worker = self.library / "worker"
        self.library.mkdir(exist_ok=True)
        worker.write_bytes(b"pasted fixture")
        launches = {"org.example.first": {}, "org.example.second": {}}
        versions = dict(zip(launches, ("a" * 32, "b" * 32)))
        stopped = Event()

        @contextmanager
        def daemon(*_args, **_kwargs):
            try:
                yield {}, b"{}", io.BytesIO()
            finally:
                stopped.set()

        with (mock.patch.object(ipa, "native_machine", return_value=0x8664),
              mock.patch.object(ipa, "isolated_pasteboard_version", side_effect=lambda _lib, key: versions[key]),
              mock.patch.object(ipa, "pasteboard_components", return_value=(Path("sessiond.exe"), worker)),
              mock.patch.object(ipa, "pasteboard_daemon", side_effect=daemon),
              mock.patch.object(ipa, "run") as launch):
            with self.assertRaisesRegex(RuntimeError, "pasteboard catalog startup failed"):
                ipa.run_pasteboard_group(self.library, Path("ios"), launches)
            launch.assert_not_called()
        self.assertTrue(stopped.is_set())

    def test_private_group(self):
        identifier, name = "org.example.groups", "group.app.ish.iSH"

        def image(names):
            xml = plistlib.dumps({"com.apple.security.application-groups": names})
            slot = struct.pack(">II", 0xfade7171, len(xml) + 8) + xml
            blob = struct.pack(">5I", 0xfade0cc0, len(slot) + 20, 1, 5, 20) + slot
            return struct.pack("<12I", 0xfeedfacf, 0x100000c, 0, 2, 1, 16, 0, 0,
                               0x1d, 16, 48, len(blob)) + blob

        def launch(*args):
            with mock.patch.object(ipa, "stage_uikit"), mock.patch.object(ipa, "launch_host", return_value=0) as start:
                self.assertEqual(ipa.main(["--library", str(self.library), "run", "--auto-uikit",
                                           "--window", "--reuse-window", "--sysroot", "ios", *args, identifier]), 0)
                return [v for v in start.call_args.args[0] if str(v).startswith("IUWP_PRIVATE_APP_GROUP=")]

        payload = image([name, name, "group.second", "group.", "group..a", "group.bad/../x", 42, "other"])
        self.package(identifier, {"程序": payload})
        self.cli("install", self.archive)
        app, = self.listing()["apps"]
        self.assertEqual(app["groups"], [name, "group.second"])
        self.assertIsNone(app["privateGroup"])
        self.assertEqual(launch(), [])
        self.cli("private-group", "--name", "group.other", "--", identifier, code=125)
        self.cli("private-group", "--name", name, "--", identifier)
        self.assertEqual(self.listing()["apps"][0]["privateGroup"], name)
        self.assertEqual(launch(), ["IUWP_PRIVATE_APP_GROUP=" + name])
        override = "IUWP_PRIVATE_APP_GROUP=group.second"
        self.assertEqual(launch("--guest-env", override), [override])
        self.cli("install", self.archive)
        self.assertEqual(launch(), ["IUWP_PRIVATE_APP_GROUP=" + name])
        self.package(identifier, {"程序": image(["group.second"])})
        self.cli("install", self.archive)
        self.assertEqual(launch(), [])
        self.assertIsNone(self.listing()["apps"][0]["privateGroup"])
        home = ipa.location(self.library, identifier)
        marker = home / "data/Documents/keep"
        marker.write_bytes(b"keep")
        self.cli("private-group", "--name", "group.second", identifier)
        self.cli("private-group", "--clear", "--", identifier)
        self.assertEqual(launch(), [])
        self.assertEqual(marker.read_bytes(), b"keep")
        self.assertEqual(ipa.group_hints(payload, 48, len(payload) - 49), [])
        self.assertEqual(ipa.group_hints(payload[:68], 48, 20), [])
        (home / "private-group.txt").hardlink_to(marker)
        self.cli("private-group", "--name", "group.second", identifier, code=125)
        self.assertEqual(marker.read_bytes(), b"keep")

    def test_missing_library(self):
        self.assertEqual(self.listing(), dict(apps=[], issues=[]))
        self.assertFalse(self.library.exists())

    def test_confirmed_update(self):
        identifier = "org.example.demo"
        self.package(identifier, CFBundleVersion="1")
        self.cli("install", "--new-only", self.archive)
        data = ipa.location(self.library, identifier) / "data" / "Documents" / "saved"
        data.write_bytes(b"previous data")
        self.package("org.example.other")
        self.cli("install", "--expected-id", identifier, self.archive, code=125)
        self.assertFalse(ipa.location(self.library, "org.example.other").exists())
        self.assertEqual(self.listing()["apps"][0]["build"], "1")
        self.package(identifier, CFBundleVersion="2")
        self.cli("install", "--expected-id", identifier, self.archive)
        self.assertEqual(self.listing()["apps"][0]["build"], "2")
        self.assertEqual(data.read_bytes(), b"previous data")

    def test_new_only_and_metadata(self):
        identifier = "org.example.demo"
        icon = io.BytesIO()
        Image.new("RGBA", (12, 12), "red").save(icon, format="PNG")
        self.package(identifier, {"Icon@2x.png": icon.getvalue()}, CFBundleIconFile="Icon.png",
                     CFBundleDisplayName="原始", CFBundleName="备用", CFBundleVersion="42",
                     CFBundleShortVersionString="2.1")
        self.assertEqual(self.cli("install", "--new-only", self.archive), identifier)
        home = ipa.location(self.library, identifier)
        shell = home / "shell.ico"
        with Image.open(shell, formats=["ICO"]) as ico:
            self.assertTrue({(16, 16), (32, 32), (48, 48), (256, 256)} <= ico.ico.sizes())
            self.assertEqual(ico.ico.getimage((32, 32)).getpixel((16, 16)), (255, 0, 0, 255))
        before = {path: path.stat().st_mtime_ns for path in home.rglob("*")}
        self.package(identifier, CFBundleName="更新")
        self.assertEqual(self.cli("install", "--new-only", self.archive, code=ipa.ALREADY_INSTALLED), identifier)
        result = self.listing()
        self.assertEqual(result["issues"], [])
        app, = result["apps"]
        png = base64.b64decode(app.pop("icon"), validate=True)
        with Image.open(io.BytesIO(png)) as image:
            self.assertEqual(image.getpixel((0, 0)), (255, 0, 0, 255))
        self.assertEqual(app, dict(identifier=identifier, name="原始", version="2.1", build="42",
                                   embedded=True, data=str((home / "data").resolve())))
        self.assertEqual({path: path.stat().st_mtime_ns for path in home.rglob("*")}, before)
        self.assertEqual(self.cli("install", self.archive), identifier)
        updated, = self.listing()["apps"]
        self.assertEqual(updated["name"], "更新")
        self.assertIsNone(updated["icon"])
        self.assertFalse(shell.exists())
        self.assertEqual(updated["data"], app["data"])

    def test_shell_icon_update(self):
        identifier = "org.example.icon"
        home = ipa.location(self.library, identifier)
        shell = home / "shell.ico"
        for color in ("red", "blue"):
            icon = io.BytesIO()
            Image.new("RGBA", (64, 32), color).save(icon, format="PNG")
            self.package(identifier, {"Main.png": icon.getvalue()}, CFBundleIconFile="Main.png")
            self.cli("install", self.archive)
            with Image.open(shell, formats=["ICO"]) as ico:
                self.assertEqual(ico.getpixel((128, 128)), Image.new("RGBA", (1, 1), color).getpixel((0, 0)))
                self.assertEqual(ico.getpixel((0, 0))[3], 0)
        other = self.library / "other"
        other.hardlink_to(shell)
        self.package(identifier)
        self.cli("install", self.archive)
        self.assertTrue(shell.samefile(other))
        other.unlink()
        shell.write_bytes(b"unmanaged")
        self.cli("install", self.archive)
        self.assertEqual(shell.read_bytes(), b"unmanaged")

    def test_invalid_executable_is_not_an_update(self):
        self.package("org.example.empty", {"程序": b""})
        self.assertEqual(self.cli("install", "--new-only", self.archive, code=3), "")
        self.assertFalse(self.library.exists())

    def test_launch_after_update(self):
        identifier = "org.example.presenter"
        command = ["--library", str(self.library), "run", "--window", "--sysroot", "system",
                   "--auto-uikit", "--", identifier]
        for kind, bridge in ((0x0f, False), (1, True), (0x0f, False)):
            self.package(identifier, {"程序": executable(kind)})
            self.cli("install", self.archive)
            _, current = ipa.installation(ipa.location(self.library, identifier))
            with mock.patch.object(ipa, "stage_uikit") as stage, mock.patch.object(ipa, "launch_host") as launch:
                ipa.main(command)
                argv = launch.call_args.args[0]
                self.assertEqual(argv[-1], current / "程序")
                self.assertEqual("--uikit-runtime" in argv, bridge)
                self.assertEqual(stage.called, bridge)

    def test_library_junction_is_rejected_before_install(self):
        import _winapi
        target = self.library.parent / "target"
        target.mkdir()
        _winapi.CreateJunction(str(target), str(self.library))
        self.package("org.example.link")
        self.cli("install", self.archive, code=125)
        self.assertEqual(list(target.iterdir()), [])
        self.cli("list", code=125)
        with self.assertRaisesRegex(ValueError, "unexpected link"):
            ipa.run(self.library, "org.example.link", [], None)

    def test_localized_names(self):
        files = {
            "zh_CN.lproj/InfoPlist.strings": plistlib.dumps({"CFBundleDisplayName": "中国"}, fmt=plistlib.FMT_BINARY),
            "zh-Hans.lproj/InfoPlist.strings": ('/* CFBundleName = "注释"; */\n'
                                                'CFBundleName = "简体";').encode("utf-16"),
            "fr.lproj/InfoPlist.strings": b'// CFBundleName = "unused";\n"CFBundleName" = "fran\\U00e7ais";',
            "de.lproj/InfoPlist.strings": plistlib.dumps({"CFBundleDisplayName": "Deutsch"}),
        }
        self.package("org.example.localized", files, CFBundleDisplayName="Default", CFBundleDevelopmentRegion="de")
        self.cli("install", self.archive)
        for tag, name in (("zh-CN", "中国"), ("zh-SG", "简体"), ("fr_CA", "français"), ("it", "Deutsch")):
            with self.subTest(locale=tag):
                self.assertEqual(self.listing("--locale", tag)["apps"][0]["name"], name)

    def test_embedded_definition(self):
        self.fixture("defined", executable(0x0e))
        self.fixture("imported", executable(1))
        self.fixture("debug", executable(0xee))
        self.fixture("prefix", executable(symbol=b"_iuwp_submit_frame_extra"))
        self.fixture("stripped", struct.pack("<8I", 0xfeedfacf, 0x100000c, 0, 2, 0, 0, 0, 0)
                     + b"_iuwp_submit_frame\0")
        result = self.listing()
        self.assertEqual(result["issues"], [])
        self.assertEqual([app["name"] for app in result["apps"]], ["App"] * 5)
        self.assertEqual({app["identifier"]: app["embedded"] for app in result["apps"]},
                         dict(defined=True, imported=False, debug=False, prefix=False, stripped=False))

    def test_corrupt_records_are_isolated(self):
        self.fixture("valid")
        for identifier, changes in (("identity", dict(identifier="valid")), ("version", dict(version="../valid")),
                                    ("path", dict(executable="..\\outside")), ("schema", dict(version=1))):
            manifest = self.fixture(identifier).parent / "current.json"
            manifest.write_text(json.dumps(json.loads(manifest.read_bytes()) | changes), encoding="utf-8")
        (self.fixture("json").parent / "current.json").write_bytes(b"{")
        (self.fixture("plist") / "Info.plist").write_bytes(b"broken")
        (self.fixture("date") / "Info.plist").write_bytes(b"<plist><date>bad</date></plist>")
        (self.fixture("empty") / "Info.plist").write_bytes(b"<plist><key>unpaired</key></plist>")
        self.fixture("truncated", executable()[:-4])
        result = self.listing()
        self.assertEqual([app["identifier"] for app in result["apps"]], ["valid"])
        self.assertEqual(len(result["issues"]), 9)

    def test_reject_junctions(self):
        import _winapi
        outside = self.fixture("valid")
        data = self.fixture("linked-data").parent / "data"
        data.rmdir()
        _winapi.CreateJunction(str(outside), str(data))
        localized = self.fixture("linked-strings") / "fr.lproj"
        _winapi.CreateJunction(str(outside), str(localized))
        result = self.listing("--locale", "fr")
        self.assertEqual([app["identifier"] for app in result["apps"]], ["valid"])
        self.assertEqual(len(result["issues"]), 2)


if __name__ == "__main__":
    unittest.main()
