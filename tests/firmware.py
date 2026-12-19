"""Optional integration tests. Supply a locally extracted Apple system directory."""
import io
import math
import plistlib
import re
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

from PIL import Image, ImageChops

from ipa import HOST, BUILD, ROOT, launcher, package
from ld64 import linker
from taplamp import SOURCE, ZIG, check_image


def build_scene_probe(folder, sample):
    # Reuse ControlProbe's scene manifest and the SDK-free ioswine declarations.
    # Keep the probe and all build products private to this test.
    name = sample.capitalize() + "Probe"
    bundle = folder / f"{name}.app"
    bundle.mkdir()
    info = plistlib.loads((SOURCE / "ControlProbe/Info.plist").read_bytes())
    info.update(CFBundleIdentifier=f"org.iuwp.{name.lower()}", CFBundleName=name, CFBundleExecutable=name)
    (bundle / "Info.plist").write_bytes(plistlib.dumps(info))
    obj, exe = folder / f"{sample}.o", bundle / name
    guest = ROOT / "tests/guest"
    shared = SOURCE / "TapLamp"
    frameworks = [ROOT / "tests/system/Foundation.tbd"] if sample in ("page", "webdom") else []
    if sample in ("webkit", "webdom"):
        frameworks.append(ROOT / "tests/system/WebKit.tbd")
    ui_stub = guest / ("board.tbd" if sample == "board" else "scroll.tbd")
    objc_stub = shared / "libobjc.tbd"
    if sample == "documents":
        ui_stub = SOURCE / "DocumentPickerProbe/UIKit.tbd"
        objc_stub = SOURCE / "ControlProbe/libobjc.tbd"  # objc_msgSendSuper2 for the delegate
        frameworks.extend([SOURCE / "DocumentPickerProbe/UniformTypeIdentifiers.tbd",
                           SOURCE / "EditProbe/Foundation.tbd"])
    subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-nostdlib",
                    "-fno-stack-protector", "-fblocks", "-O2", "-fobjc-arc", "-c", guest / f"{sample}.m",
                    "-o", obj], check=True)
    subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-e", "_main", "-o", exe, obj, ui_stub, *frameworks,
                    objc_stub, shared / "CoreFoundation.tbd", shared / "libSystem.tbd"], check=True)
    check_image(exe.read_bytes(), frameworks)
    return exe, info["CFBundleIdentifier"]


class Firmware(unittest.TestCase):
    def assert_probe(self, result, probe, *warnings):
        # NSLog reaches stderr via writev. Accept only complete, known
        # diagnostics for this probe. Fail on other output or nonzero exit.
        self.assertEqual(result.returncode, 0, result.stderr[-1000:])
        prefix = rb"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+ " + probe + rb"\[\d+:\d+\] "
        for line in result.stderr.splitlines():
            self.assertTrue(any(re.fullmatch(prefix + re.escape(w), line) for w in warnings if w), line)

    def test_unmodified_taplamp(self):
        ipa = BUILD / "TapLamp.ipa"
        archive = ipa.read_bytes()
        with zipfile.ZipFile(ipa) as source:
            expected = {Path(name).name: source.read(name) for name in source.namelist()}
        info = plistlib.loads(expected["Info.plist"])
        self.assertNotIn("NSPrincipalClass", info)
        self.assertNotIn(b"iuwp", expected[info["CFBundleExecutable"]].lower())
        self.assertTrue((SYSROOT / "System/Library/Fonts/Core/SFUI.ttf").is_file(),
                        "extract the matching SFUI.ttf for the UIKit text test")
        with tempfile.TemporaryDirectory() as tmp:
            library = Path(tmp) / "apps"
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
            bundle = next(library.glob("*/*/Info.plist")).parent
            def installed():
                return {p.name: p.read_bytes() for p in bundle.iterdir()}
            self.assertEqual(installed(), expected)
            titles = []
            for state, options, color in (("off", [], (0, 0, 255)), ("on", ["--tap", "0.5,0.5"], (255, 255, 0))):
                frame = Path(tmp) / f"{state}.bmp"
                p = subprocess.run([*cli, "run", "--uikit", "--sysroot", SYSROOT, "--display",
                                    "320x480", "--frame", frame, *options, info["CFBundleIdentifier"]],
                                   capture_output=True, timeout=190)
                output = b"TapLamp: scene connected (OFF)\n"
                if options:
                    output += b"TapLamp: touchUpInside -> ON\n"
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, output, b""))
                with Image.open(frame, formats=["BMP"]) as image:
                    self.assertEqual(image.size, (320, 480))
                    self.assertEqual(image.getpixel((80, 120)), color)
                    # Check title geometry and glyph diversity. A row of
                    # identical LastResort boxes must not pass as text.
                    red = image.getchannel("R")
                    if options:
                        red = red.point(lambda v: 255 - v)
                    left, top, right, bottom = red.getbbox()
                    self.assertTrue(150 < right - left < 280 and top < 240 < bottom)
                    self.assertGreater(len(set(red.tobytes())), 50)
                    titles.append(red.tobytes())
                    image.save(BUILD / f"taplamp-{state}.png")
                self.assertEqual(installed(), expected)
            self.assertNotEqual(titles[0], titles[1])
            self.assertEqual(ipa.read_bytes(), archive)

    def edit_destination(self, text, keys, output, *, then=()):
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            install = subprocess.run([*cli, "install", BUILD / "EditProbe.ipa"], capture_output=True, check=True)
            frame = Path(tmp) / "edit.bmp"
            p = subprocess.run([*cli, "run", "--auto-uikit", "--sysroot", SYSROOT, "--display", "360x780",
                                "--instruction-limit", "2200000000", "--frame", frame, "--tap", "0.2,0.4",
                                "--type-text", text, *(arg for key in keys for arg in ("--key", key)), *then,
                                install.stdout.strip().decode("ascii")], capture_output=True, timeout=190)
            # The minimal system directory has no predictive typing lexicon.
            reason = b"Could not determine the location of the base unigrams file, or one was not provided."
            warnings = [b"Lexicon creation for en_US failed: Error Domain=com.apple.Lexicon.ErrorDomain "
                        b'Code=0 "' + reason + b'" UserInfo={NSLocalizedDescription=' + reason + b"}"]
            if "--tap" in then and "cut" in then and "--local-pasteboard" not in then:
                # The delayed UIKit save can run after focus changes. This
                # guest has no pasteboard daemon. Assert the cut and restored
                # text separately using the edit delegate's actual callbacks.
                warnings.append(b"Could not save pasteboard named com.apple.UIKit.pboard.general. "
                                b'Error: Error Domain=PBErrorDomain Code=7 "Cannot connect to pasteboard server." '
                                b"UserInfo={NSLocalizedDescription=Cannot connect to pasteboard server.}")
            self.assert_probe(p, b"EditProbe", *warnings)
            self.assertIn(b"focus field=destination start=0 length=0 textLength=0", p.stdout)
            self.assertIn(b"field=destination firstResponder=1 keyWindow=1", p.stdout)
            with Image.open(frame) as image:
                self.assertEqual(image.size, (360, 780))
                image.save(BUILD / output)
                return p.stdout, image.crop((25, 289, 335, 335)).convert("RGB")

    def test_text_field(self):
        stdout, _ = self.edit_destination("Mango", ["select-all", "copy", "backspace", "paste",
                                                    "select-all", "cut", "paste"], "EditProbe.png")
        # Both copy/delete/paste and cut/paste must restore the exact
        # fixture value. Select All and Copy alone must not send edits.
        value = b"EditProbe: edit field=destination start=5 length=0 textLength=5 matchesFixture=1"
        empty = b"EditProbe: edit field=destination start=0 length=0 textLength=0 matchesFixture=0"
        edits = [line for line in stdout.splitlines() if line.startswith(b"EditProbe: edit ")]
        self.assertEqual(edits, [value, empty, value, empty, value])
        self.assertEqual(stdout.count(b"selection field=destination start=0 length=5 "), 2)

    def test_keyboard_navigation(self):
        # Remove the prefix, delete one whole emoji, then select the other
        # and reverse Shift movement. Delete at the end must have no effect.
        stdout, _ = self.edit_destination("中Ma🙂🙂ngo", [
            "home", "delete", "right", "right", "delete", "shift-right", "shift-right",
            "shift-left", "delete", "end", "delete", "shift-left", "shift-left",
            "shift-right", "shift-home", "shift-end", "right", "left"], "EditProbe-nav.png")
        edits = re.findall(rb"edit field=destination start=(\d+) length=0 textLength=(\d+) matchesFixture=(\d)", stdout)
        self.assertEqual(edits, [(b"10", b"10", b"0"), (b"0", b"9", b"0"),
                                 (b"2", b"7", b"0"), (b"2", b"5", b"1")])
        selections = re.findall(rb"selection field=destination start=(\d+) length=(\d+) textLength=5 ", stdout)
        self.assertEqual(selections[-6:], [(b"4", b"1"), (b"3", b"2"), (b"4", b"1"),
                                          (b"0", b"5"), (b"5", b"0"), (b"4", b"0")])

    def test_interleaved_edit(self):
        self.interleaved_edit("EditProbe-ordered.png")

    def test_local_pasteboard_edit(self):
        # Both runtime libraries must load. A delayed save may no longer
        # report a missing pasteboard server after focus changes.
        self.interleaved_edit("EditProbe-local.png", "--local-pasteboard")

    def test_explicit_pasteboard_transfer(self):
        # Import Mango. Replace both the selection and the capture clipboard.
        # Export must recover Mango without editing the control or copying
        # the current selection. Only the final ordinary paste edits it.
        stdout, _ = self.edit_destination(
            "Mango", ["select-all", "copy", "import-pasteboard"], "EditProbe-transfer.png",
            then=["--local-pasteboard", "--wait-frames", "1", "--type-text", "Plum",
                  "--key", "select-all", "--key", "copy", "--key", "export-pasteboard", "--key", "paste"])
        edits = [line.split(b"textLength=")[1] for line in stdout.splitlines()
                 if line.startswith(b"EditProbe: edit field=destination ")]
        self.assertEqual(edits, [b"5 matchesFixture=1", b"4 matchesFixture=0", b"5 matchesFixture=1"])

    def interleaved_edit(self, output, *flags):
        # Preserve the private clipboard across a frame, then tap outside
        # the text field only after UIKit has applied all edits.
        stdout, _ = self.edit_destination(
            "Man", [], output,
            then=[*flags, "--wait-frames", "1", "--type-text", "go", "--key", "select-all",
                  "--key", "cut", "--wait-frames", "1", "--key", "paste", "--tap", "0.5,0.9"])
        edits = [line.split(b"textLength=")[1] for line in stdout.splitlines()
                 if line.startswith(b"EditProbe: edit field=destination ")]
        self.assertEqual(edits, [b"3 matchesFixture=0", b"5 matchesFixture=1",
                                 b"0 matchesFixture=0", b"5 matchesFixture=1"])

    def test_mixed_text(self):
        text = "你好 🙂 iUWP 🍎"
        n = len(text.encode("utf-16-le")) // 2
        stdout, field = self.edit_destination(text, ["select-all", "cut", "paste"], "EditProbe-emoji.png")
        edits = [line.split(b"textLength=")[1].split()[0] for line in stdout.splitlines()
                 if line.startswith(b"EditProbe: edit field=destination ")]
        self.assertEqual(edits, [str(n).encode(), b"0", str(n).encode()])
        # A replacement box preserves NSString length. Check for both the
        # yellow smile and the red apple in the restored text itself.
        colors = field.getcolors(field.width * field.height)
        self.assertGreater(sum(count for count, (r, g, b) in colors if r > 200 and g > 160 and b < 100), 30)
        self.assertGreater(sum(count for count, (r, g, b) in colors if r > 175 and g < 120 and b < 110), 30)

    def check_protected_field(self, point, *extra):
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            install = subprocess.run([*cli, "install", BUILD / "EditProbe.ipa"], capture_output=True, check=True)
            frame = Path(tmp) / "selection.bmp"
            p = subprocess.run([*cli, "run", "--uikit", "--trace", "--sysroot", SYSROOT, "--display", "360x780",
                                "--instruction-limit", "2200000000", "--frame", frame, "--tap", point,
                                "--key", "select-all", "--key", "copy", "--key", "cut", "--key", "paste",
                                *extra, install.stdout.strip().decode("ascii")], capture_output=True, timeout=190)
            self.assertEqual(p.returncode, 0, p.stderr[-1000:])
            return p

    def test_secure_field_shortcuts(self):
        p = self.check_protected_field("0.73,0.123")
        self.assertIn(b"selection field=secure start=0 length=8 textLength=8 matchesFixture=1", p.stdout)
        self.assertNotIn(b"edit field=secure", p.stdout)
        # Reject exporting the selection before a copy reaches the host.
        # The private paste buffer stays empty.
        self.assertNotIn(b" mig=4 ndr=", p.stderr)
        self.assertIn(b" mig=5 ndr=", p.stderr)

    def test_readonly_field_shortcuts(self):
        p = self.check_protected_field("0.25,0.123", "--key", "delete", "--key", "home",
                                       "--key", "shift-right", "--key", "delete")
        self.assertIn(b"selection field=readonly start=0 length=1 textLength=10 matchesFixture=1", p.stdout)
        self.assertIn(b"selection field=readonly start=0 length=10 textLength=10 matchesFixture=1", p.stdout)
        self.assertNotIn(b"edit field=readonly", p.stdout)
        # Copy transfers once. Cut must not copy again and Paste must not
        # read the clipboard on behalf of a noneditable control.
        copies = [line for line in p.stderr.splitlines() if b" mig=4 ndr=" in line]
        self.assertEqual(len(copies), 1)
        self.assertIn(b" kr=0 ", copies[0])
        self.assertNotIn(b" mig=5 ndr=", p.stderr)

    def document_picker(self, root, *options, multiple=False, in_place=False):
        library = root / "apps"
        cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
        ipa = BUILD / "DocumentPickerProbe.ipa"
        if multiple:
            exe, _ = build_scene_probe(root, "documents")
            ipa = root / "Documents.ipa"
            with zipfile.ZipFile(ipa, "x") as archive:
                for file in (exe, exe.parent / "Info.plist"):
                    archive.write(file, f"Payload/{exe.parent.name}/{file.name}")
            if in_place:
                options = (*options, "--guest-env", "PROBE_OPEN_IN_PLACE=1")
        install = subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
        identifier = install.stdout.strip().decode("ascii")
        frame = root / "picker.bmp"
        p = subprocess.run([*cli, "run", "--auto-uikit", "--sysroot", SYSROOT, "--display", "360x780",
                            "--instruction-limit", "2600000000", "--frame", frame, "--tap", "0.5,0.15625",
                            *options, identifier], capture_output=True, timeout=190)
        self.assertEqual((p.returncode, p.stderr), (0, b""), p.stdout)
        with Image.open(frame, formats=["BMP"]) as image:
            self.assertEqual(image.size, (360, 780))
        prefix = b"DocumentPickerProbe: "
        events = [line[len(prefix):] for line in p.stdout.splitlines() if line.startswith(prefix)]
        if multiple:
            self.assertIn(f"initialized=1 open=1 multiple=1 asCopy={int(not in_place)}".encode(), events)
        else:
            self.assertIn(b"open=1 asCopy=1 multiple=0 delegate=1 cancels=0 picks=0", events)
            self.assertIn(b"initialized=1 open=1", events)
        callbacks = [line for line in events if line.startswith((b"cancel=", b"pick=", b"copy "))]
        inbox = launcher.location(library, identifier) / "data/tmp/Inbox"
        return callbacks, inbox

    def test_document_picker_cancel(self):
        with tempfile.TemporaryDirectory() as tmp:
            callbacks, inbox = self.document_picker(Path(tmp), "--cancel-picker")
            self.assertEqual(callbacks, [b"cancel=1 open=1 current=1"])
            self.assertEqual([p for p in inbox.rglob("*") if p.is_file()], [])

    def test_document_picker_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            source = root / "选择 文档.txt"
            payload = b"ioswine picker\0\xff\n"
            source.write_bytes(payload)
            before = source.stat()
            callbacks, inbox = self.document_picker(root, "--pick-file", source,
                                                     "--guest-env", "IOSWINE_DOCPICKER_FIXTURE_BYTES=1")
            self.assertEqual(callbacks, [b"pick=1 open=1 current=1 urls=1", b"copy fileURL=1 bytes=17 exact=1"])
            copies = [p for p in inbox.rglob("*") if p.is_file()]
            self.assertEqual(len(copies), 1, copies)
            copy = copies[0]
            self.assertEqual(copy.parent.parent, inbox)
            self.assertTrue(copy.parent.match("r*"))
            self.assertFalse(copy.samefile(source))
            self.assertTrue(copy.stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY)
            self.assertEqual(copy.read_bytes(), payload)
            self.assertEqual(source.read_bytes(), payload)
            self.assertEqual(source.stat().st_mtime_ns, before.st_mtime_ns)
            self.assertEqual(source.stat().st_file_attributes, before.st_file_attributes)

    def test_document_picker_multiple(self):
        # The same basename in two folders catches accidental overwrite. Only
        # the delegate's ordered byte reads can distinguish the two URLs.
        for multiple, in_place in ((True, False), (False, False), (True, True)):
            with self.subTest(multiple=multiple, in_place=in_place), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp).resolve()
                name = "同名 文档.txt"
                first, second = root / "Z" / name, root / "A" / name
                data = [b"first\0\xff", b"second\0\xfe"]
                for source, payload in zip((first, second), data):
                    source.parent.mkdir()
                    source.write_bytes(payload)
                callbacks, inbox = self.document_picker(root, "--pick-file", first, "--pick-file", second,
                                                        multiple=multiple, in_place=in_place)
                self.assertEqual([first.read_bytes(), second.read_bytes()], data)
                if not multiple or in_place:
                    self.assertEqual(callbacks, [b"cancel=1 open=1 current=1"])
                    self.assertEqual(list(inbox.rglob("*")), [])
                    continue
                expected = [f"copy name={name} length={len(p)} bytes={p.hex()}".encode() for p in data]
                self.assertEqual(callbacks, [b"pick=1 open=1 current=1 urls=2", *expected])
                copies = [p for p in inbox.rglob("*") if p.is_file()]
                self.assertCountEqual([p.read_bytes() for p in copies], data)
                self.assertEqual(len({p.parent for p in copies}), 2)
                for copy in copies:
                    self.assertEqual((copy.parent.parent, copy.name), (inbox, name))
                    self.assertTrue(copy.stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY)
                    self.assertFalse(copy.samefile(first) or copy.samefile(second))

    def photo_picker(self, turns, name=None, payload=None, *, copied=False):
        root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        cli = [sys.executable, ROOT / "tools/ipa.py", "--library", root / "apps"]
        install = subprocess.run([*cli, "install", BUILD / "PhotoPickerProbe.ipa"],
                                 capture_output=True, check=True)
        identifier = install.stdout.strip().decode("ascii")
        options = ["--cancel-picker"]
        if name:
            source = root / name
            source.write_bytes(payload)
            before = source.stat()
            options = ["--pick-file", source]
        # UIKit can delay presentation across several frames. Every request
        # must finish before the next tap, even when the same picker reopens.
        for kind in turns:
            y = {"modern": "0.25", "legacy": "0.75"}[kind]
            options.extend(["--tap", "0.5," + y, "--wait-picker"])
        frame = root / "photo.bmp"
        result = subprocess.run([*cli, "run", "--auto-uikit", "--sysroot", SYSROOT,
                                 "--display", "360x780", "--instruction-limit", "4200000000",
                                 "--timeout-ms", "180000", "--frame", frame, *options, identifier],
                                capture_output=True, timeout=200)
        self.assertEqual((result.returncode, result.stderr), (0, b""), result.stdout)
        with Image.open(frame, formats=["BMP"]) as image:
            self.assertEqual(image.size, (360, 780))
            self.assertEqual(image.getpixel((10, 100))[:3], (0, 0, 255))
            self.assertEqual(image.getpixel((10, 680))[:3], (0, 0, 0))
        prefix = "PhotoPickerProbe: "
        events = [line.removeprefix(prefix) for line in result.stdout.decode().splitlines()
                  if line.startswith(prefix)]
        self.assertEqual([line for line in events if line.startswith("open=")],
                         [f"open={i} kind={kind}" for i, kind in enumerate(turns, 1)])
        inbox = launcher.location(root / "apps", identifier) / "data/tmp/Inbox"
        copies = [p for p in inbox.rglob("*") if p.is_file()]
        self.assertEqual(len(copies), int(copied), (copies, events))
        if name:
            self.assertEqual(source.read_bytes(), payload)
            self.assertEqual(source.stat().st_mtime_ns, before.st_mtime_ns)
        if copied:
            self.assertFalse(copies[0].samefile(source))
            self.assertEqual(copies[0].read_bytes(), payload)
            self.assertTrue(copies[0].stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY)
        return [line for line in events if not line.startswith("open=")]

    def test_photos_provider(self):
        png = bytes(int(v, 16) for v in (SOURCE / "PhotoPickerProbe/pixel.inc").read_text().split(","))
        events = self.photo_picker(["modern", "modern", "legacy"], "照片 1.PNG", png, copied=True)
        self.assertEqual(events, [
            "modern callback=1 open=1 current=1 results=1",
            "provider open=1 png=1 bytes=69 exact=1 error=0",
            "modern callback=2 open=2 current=1 results=0",
            "legacy available=1 images=1",
            "legacy cancel callback=3 open=3 current=1",
            "legacy dismissed open=3 restored=1",
        ])

    def test_photos_legacy(self):
        jpeg = io.BytesIO()
        Image.new("RGB", (1, 1), "white").save(jpeg, "JPEG")
        payload = jpeg.getvalue()
        events = self.photo_picker(["legacy", "legacy"], "样本.Jpeg", payload, copied=True)
        # The upstream exact flag compares against its built-in PNG.
        self.assertEqual(events, [
            "legacy available=1 images=1",
            "legacy callback=1 open=1 current=1 typeImage=1 pixel=1 fileURL=1 "
            f"bytes={len(payload)} exact=0",
            "legacy dismissed open=1 restored=1",
            "legacy available=1 images=1",
            "legacy cancel callback=2 open=2 current=1",
            "legacy dismissed open=2 restored=1",
        ])

    def test_photos_reject_invalid_file(self):
        events = self.photo_picker(["modern"], "invalid.png", b"not a picture")
        self.assertEqual(events, ["modern callback=1 open=1 current=1 results=0"])

    def test_photos_cancel(self):
        events = self.photo_picker(["legacy", "modern"])
        self.assertEqual(events, [
            "legacy available=1 images=1",
            "legacy cancel callback=1 open=1 current=1",
            "legacy dismissed open=1 restored=1",
            "modern callback=2 open=2 current=1 results=0",
        ])

    def test_button_drag(self):
        # The original ControlProbe logs timestamps and phases before UIKit
        # dispatch. Leave the button while pressed: no touchUpInside callback.
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            subprocess.run([*cli, "install", BUILD / "ControlProbe.ipa"], capture_output=True, check=True)
            p = subprocess.run([*cli, "run", "--uikit", "--sysroot", SYSROOT,
                                "--display", "360x480", "--frame", Path(tmp) / "swipe.bmp",
                                "--swipe", "0.333333,0.3125,0.333333,0.9",
                                "org.ioswine.fixture.controlprobe"], capture_output=True, timeout=190)
            self.assertEqual((p.returncode, p.stderr), (0, b""), p.stdout)
            events = p.stdout.splitlines()
            self.assertEqual(len(events), 6, events)
            times = []
            for phase, line in zip((0, 1, 1, 1, 1, 3), events):
                self.assertTrue(line.startswith(f"ControlProbe: phase={phase} time=".encode()), line)
                self.assertIn(b"view=UIButton", line)
                times.append(float(line.split(b"time=")[1].split()[0]))
            for actual, offset in zip(times, (0, 35, 70, 280, 315, 350)):
                self.assertAlmostEqual((actual - times[0]) * 1000, offset, delta=.002)

    def test_webkit_agent(self):
        self.run_web_probe("webkit", ["--guest-env", "IUWP_WEBKIT_LOCAL_JS=1"])

    def test_webcore_dom(self):
        if not (SYSROOT / "System/Library/PrivateFrameworks/WebCore.framework/Info.plist").is_file():
            self.skipTest("extract WebCore.framework/Info.plist from the matching OS Cryptex")
        self.run_web_probe("webdom", ["--guest-env", "IUWP_WEBKIT_BUNDLE_DOM=1"])

    def run_web_probe(self, sample, options):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            exe, identifier = build_scene_probe(folder, sample)
            if sample == "webdom":
                # A native handler replaces the first document while its
                # second message is still queued. Only the new page may reply.
                (exe.parent / "first.html").write_text(
                    "<!doctype html><script>const h=webkit.messageHandlers.terminal;"
                    "h.postMessage('next'); h.postMessage('stale');</script>", encoding="utf8")
                (exe.parent / "index.html").write_text(
                    '<!doctype html><meta name="viewport" content="width=device-width">'
                    '<style>body{background:#19344a;margin:0}#terminal{height:100vh}</style>'
                    '<div id="terminal">ready</div><script src="term.js"></script>', encoding="utf8")
                (exe.parent / "term.js").write_text(
                    "const channel = window.webkit.messageHandlers.terminal; channel.postMessage('start');"
                    "const panel = document.getElementById('terminal'); panel.append(' 42');"
                    "let taps=0; panel.onclick = () => { channel.postMessage('tap'); setTimeout(() => {"
                    "document.body.style.background = ++taps === 1 ? '#12b479' : 'red';"
                    "channel.postMessage('timer'); }, 50); };", encoding="utf8")
                options.extend(["--wait-frames", "3", "--tap", "0.5,0.5"])
            runtime = folder / "Runtime"
            runtime.mkdir()
            launcher.stage_uikit(exe.parent, runtime)
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", launcher.prepare_data(folder),
                                "--uikit-runtime", runtime, "--bundle-id", identifier,
                                *options,
                                "--display", "360x480", "--frame", folder / "page.bmp", "--wait-frames", "3",
                                "--instruction-limit", "5000000000", "--timeout-ms", "150000", exe],
                               capture_output=True, timeout=170)
            if sample == "webdom":
                self.assertEqual(p.returncode, 0, (p.stdout, p.stderr[-1000:]))
                self.assertIn(b"bundle DOM ready", p.stdout)
                self.assertEqual(p.stdout.splitlines(), [b"bundle DOM ready", b"bundle tap", b"bundle timer"])
                with Image.open(folder / "page.bmp") as image:
                    self.assertEqual(image.getpixel((180, 240)), (18, 180, 121), image.getcolors(16))
            else:
                self.assertEqual(p.returncode, 42, (p.stdout, p.stderr[-1000:]))

    def scroll_paging(self, sample, swipes, color):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            exe, identifier = build_scene_probe(folder, sample)
            runtime, frame = folder / "Runtime", folder / "page.bmp"
            runtime.mkdir()
            launcher.stage_uikit(exe.parent, runtime)
            action = ["--swipe", "0.17,0.5,0.83,0.5", "--wait-frames", "3"]
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", launcher.prepare_data(folder),
                                "--uikit-runtime", runtime, "--bundle-id", identifier,
                                "--display", "360x480", "--frame", frame, *(action * swipes), exe],
                               capture_output=True, timeout=190)
            self.assertEqual(p.returncode, 0, (p.stdout, p.stderr[-1000:]))
            with Image.open(frame, formats=["BMP"]) as image:
                self.assertEqual(image.size, (360, 480))
                # A stuck drag at x=506 already has a green center pixel.
                # Check the full width, away from the scroll indicator.
                self.assertEqual(image.crop((0, 240, 360, 241)).getcolors(), [(360, color)], p.stdout)
            return p.stdout.splitlines()

    def test_scroll_paging(self):
        events = self.scroll_paging("scroll", 1, (0, 255, 0))
        self.assertEqual(events, [b"drag 720", b"settled 360"])

    def test_page_controller_paging(self):
        # A page can fill the display without UIKit notifying its delegate.
        # Require the first transition to finish before the next one starts.
        events = self.scroll_paging("page", 2, (0, 0, 255))
        self.assertEqual(events, [
            b"willTransition green",
            b"didFinishAnimating finished=1 completed=1 from=white visible=green",
            b"willTransition blue",
            b"didFinishAnimating finished=1 completed=1 from=green visible=blue",
        ])

    def test_scene_delegate_window(self):
        # ControlProbe owns a custom UIWindow through its scene delegate.
        # Verify real UIKit callbacks as well as the frame after dispatch.
        ipa = BUILD / "ControlProbe.ipa"
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
            for control, x, y, action in (
                ("button", 120, 150, b"button touchUpInside"),
                ("switch", 303, 253, b"switch valueChanged=1"),
                ("segment", 195, 340, b"segment valueChanged=1"),
            ):
                with self.subTest(control=control):
                    frame = Path(tmp) / f"{control}.bmp"
                    p = subprocess.run([*cli, "run", "--uikit", "--sysroot", SYSROOT,
                                        "--display", "360x480", "--frame", frame, "--tap",
                                        f"{x / 360},{y / 480}", "org.ioswine.fixture.controlprobe"],
                                       capture_output=True, timeout=190)
                    warning = (b"invalid mode 'kCFRunLoopCommonModes' provided to CFRunLoopRunSpecific - "
                               b"break on _CFRunLoopError_RunCalledWithInvalidMode to debug. "
                               b"This message will only appear once per execution.")
                    self.assert_probe(p, b"ControlProbe", warning if control == "switch" else b"")
                    events = p.stdout.splitlines()
                    self.assertEqual(len(events), 3, events)
                    self.assertTrue(events[0].startswith(b"ControlProbe: phase=0 "), events)
                    self.assertTrue(events[1].startswith(b"ControlProbe: phase=3 "), events)
                    self.assertEqual(events[2], b"ControlProbe: " + action)
                    with Image.open(frame, formats=["BMP"]) as image:
                        self.assertEqual(image.size, (360, 480))
                        bg = (0, 255, 0) if control == "switch" else (255, 255, 255)
                        self.assertEqual(image.getpixel((10, 10)), bg)
                        self.assertEqual(image.getpixel((45, 135)), (0, 0, 255))
                        # The updated title is wider than the original "Button".
                        title = image.crop((32, 128, 212, 172)).getchannel("R").getbbox()
                        self.assertIsNotNone(title)
                        width = title[2] - title[0]
                        self.assertTrue(90 < width < 160 if control == "button" else 35 < width < 80)
                        knob, track = (315, 290) if control == "switch" else (290, 315)
                        self.assertEqual(image.getpixel((knob, 253)), (255, 255, 255))
                        self.assertNotIn(image.getpixel((track, 253)), (bg, (255, 255, 255)))
                        left, right = image.getpixel((55, 340)), image.getpixel((230, 340))
                        selected, other = (right, left) if control == "segment" else (left, right)
                        self.assertEqual(selected, (255, 255, 255))
                        self.assertNotEqual(other, selected)
                        # System label colors come from CoreUI. Missing catalogs
                        # leave the correct frames and text with zero opacity.
                        for center in (86, 197):
                            label = image.crop((center - 23, 330, center + 23, 350))
                            ink = label.getchannel("G").point(lambda v: 255 if v < 128 else 0)
                            self.assertGreater(ink.histogram()[255], 15,
                                               "check CoreUI DesignLibrary color catalogs")
                        image.save(BUILD / f"control-{control}.png")

    def test_desktop_foreground(self):
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            subprocess.run([*cli, "install", BUILD / "uikit.ipa"], capture_output=True, check=True)
            p = subprocess.run([*cli, "run", "--uikit", "--sysroot", SYSROOT, "--display", "320x480",
                                "--frame", Path(tmp) / "frame.bmp", "org.iuwp.uikit", "--check-foreground"],
                               capture_output=True, timeout=150)
        self.assertEqual(p.returncode, 42, (p.stdout, p.stderr[-1000:]))
        self.assertIn(b"foreground only\n", p.stdout)

    def test_reject_invalid_ui_library(self):
        valid = (BUILD / "Runtime/iUWPUIKit.dylib").read_bytes()
        damaged = bytearray(valid)
        damaged[4096] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            runtime = Path(tmp) / "Runtime"
            runtime.mkdir()
            for image, error in ((damaged, b"invalid UIKit runtime signature"),
                                 ((BUILD / "system").read_bytes(), b"invalid UIKit runtime signature"),
                                 ((BUILD / "signed-probe").read_bytes(), b"expected a UIKit runtime dylib")):
                (runtime / "iUWPUIKit.dylib").write_bytes(image)
                p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", tmp, "--bundle-id", "org.iuwp.test",
                                    "--uikit-runtime", runtime, "--display", "320x480", "--frame",
                                    Path(tmp) / "frame.bmp", BUILD / "system"], capture_output=True, timeout=10)
                self.assertEqual(p.returncode, 125)
                self.assertIn(error, p.stderr)
                self.assertFalse((Path(tmp) / "frame.bmp").exists())

    def test_reject_invalid_pasteboard_library(self):
        name = "iUWPPasteboard.dylib"
        damaged = bytearray((BUILD / "Runtime" / name).read_bytes())
        damaged[4096] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            runtime = Path(tmp) / "Runtime"
            runtime.mkdir()
            (runtime / name).write_bytes(damaged)
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", tmp, "--bundle-id", "org.iuwp.test",
                                "--local-pasteboard", "--uikit-runtime", runtime, BUILD / "system"],
                               capture_output=True, timeout=10)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"invalid UIKit runtime signature", p.stderr)

    def test_installed_view_frame(self):
        self.check_frame("views", "360x540@1.25", (450, 675), "preview.bmp", b"")

    def test_installed_window_frame(self):
        self.check_frame("uikit", "320x480@1", (320, 480), "window.bmp",
                         b"UIKit main\nentering UIApplicationMain\n"
                         b"UIApplicationDelegate didFinishLaunching\n"
                         b"UIWindow makeKeyAndVisible returned\n"
                         b"UIApplicationDelegate didBecomeActive\n"
                         b"UIWindow frame submitted\n", "--snapshot", check_tap=True)

    def check_frame(self, sample, display, size, output, expected_output, *args, check_tap=False):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "frame.bmp"
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            subprocess.run([*cli, "install", BUILD / f"{sample}.ipa"], capture_output=True, check=True)
            def run(*guest, tap=None):
                path.unlink(missing_ok=True)
                options = ["--tap", tap] if tap else []
                p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, "--timeout-ms", "180000",
                                    "--instruction-limit", "400000000", "--display", display,
                                    "--frame", path, *options, f"org.iuwp.{sample}", *guest],
                                   capture_output=True, timeout=190)
                callbacks = b"UIView touchesBegan\nUIView touchesEnded\n" if tap else b""
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, expected_output + callbacks, b""))
                return path.read_bytes()

            initial = run(*args)
            with Image.open(path, formats=["BMP"]) as image:
                self.assertEqual(image.size, size)
                side = min(size)
                center_y = image.height // 2
                background = image.getpixel((0, 0))
                self.assertEqual(background, (15, 26, 51))
                for i, fraction in enumerate((.18, .34, .52, .26, .42, .32, .14)):
                    x = round(image.width / 2 + (i - 3) * .1 * side)
                    color = image.getpixel((x, center_y))
                    expected = (.23 + .09*i, .86 - .07*i, 1)
                    for value, unit in zip(color, expected):
                        self.assertAlmostEqual(value, unit * 255, delta=1)
                    height = sum(image.getpixel((x, y)) != background for y in range(image.height))
                    self.assertAlmostEqual(height, side * fraction, delta=2)
                    self.assertEqual(image.getpixel((x + round(.04 * side), center_y)), background)
            (BUILD / output).write_bytes(initial)
            if check_tap:
                # Tap the tallest bar. Only that bar should change, and its
                # new color should survive an independent second launch.
                selected = run("--until-tap", tap="0.4,0.5")
                with Image.open(io.BytesIO(initial)) as before, Image.open(io.BytesIO(selected)) as after:
                    self.assertEqual(after.getpixel((128, 240)), (255, 173, 20))
                    self.assertEqual(ImageChops.difference(before, after).getbbox(), (118, 156, 138, 324))
                self.assertEqual(run(*args), selected)
                (BUILD / "tapped.bmp").write_bytes(selected)

    def test_window_layers(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "layers.bmp"
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--display", "320x480",
                                "--frame", path, BUILD / "present", "layers"], capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            data = path.read_bytes()
            offset, = struct.unpack_from("<I", data, 10)
            self.assertEqual(data[offset:], struct.pack("<II", 0xff80007f, 0xc0209008))

    def test_frame_transport(self):
        runner = [HOST, "--sysroot", SYSROOT, "--display", "320x480"]
        p = subprocess.run([*runner, BUILD / "present"], capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (1, b"", b""))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "帧.bmp"
            p = subprocess.run([*runner, "--frame", path, BUILD / "present"], capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            data = path.read_bytes()
            self.assertEqual(data[:2], b"BM")
            self.assertEqual(struct.unpack_from("<iiHH", data, 18), (3, -2, 1, 32))
            offset, = struct.unpack_from("<I", data, 10)
            self.assertEqual(struct.unpack("<6I", data[offset:]),
                             (0xffff0000, 0xff00ff00, 0xff0000ff, 0x80402010, 0xff123456, 0))
            p = subprocess.run([*runner, "--frame", path, "--tap", "0.25,0.75", BUILD / "present", "tap"],
                               capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            taps = ["--tap", "0.25,0.75", "--tap", "0.75,0.25"]
            p = subprocess.run([*runner, "--frame", path, *taps, BUILD / "present", "tap", "again"],
                               capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            self.assertEqual(path.read_bytes(), data)
            waited = [*taps[:2], "--wait-frames", "2", *taps[2:]]
            p = subprocess.run([*runner, "--frame", path, *waited, BUILD / "present", "tap", "again", "wait"],
                               capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            self.assertEqual(path.read_bytes(), data)
            # The guest submits exactly two frames when no taps are scripted.
            for count, expected in (("1", 0), ("2", 125)):
                p = subprocess.run([*runner, "--frame", path, "--wait-frames", count, BUILD / "present"],
                                   capture_output=True, timeout=20)
                self.assertEqual(p.returncode, expected, p.stderr)
                if expected:
                    self.assertIn(b"before the requested frame", p.stderr)

            gesture = ["--swipe", "0.25,0.75,0.75,0.25", "--tap", "0.5,0.5"]
            p = subprocess.run([*runner, "--frame", path, *gesture, BUILD / "present", "swipe"],
                               capture_output=True, timeout=20)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            self.assertEqual(path.read_bytes(), data)
            p = subprocess.run([*runner, "--frame", path, *taps, BUILD / "present", "tap"],
                               capture_output=True, timeout=20)
            self.assertEqual(p.returncode, 125)
            self.assertIn(b"before the requested frame", p.stderr)
            for spec in ("0.25", ",0.75", "0.25,", "-0.1,0", "0,1", "0,nan", "0,0,0"):
                with self.subTest(tap=spec):
                    p = subprocess.run([*runner, "--frame", path, "--tap", spec, BUILD / "present"],
                                       capture_output=True, timeout=20)
                    self.assertEqual(p.returncode, 125)
                    self.assertIn(b"--tap", p.stderr)

    def test_frontboard(self):
        runner = [HOST, "--sysroot", SYSROOT, "--display", "393x852@3"]
        p = subprocess.run([*runner, BUILD / "frontboard"], capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (1, b"", b""))
        p = subprocess.run([*runner, "--bundle-id", "org.iuwp.frontboard", BUILD / "frontboard"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        with tempfile.TemporaryDirectory() as tmp:
            packet = Path(tmp) / "scene.bin"
            packet.write_bytes(p.stdout)
            subprocess.run([BUILD / "scene.exe", packet], check=True, timeout=10)

    def test_system_symbol(self):
        assets = SYSROOT / "System/Library/PrivateFrameworks/SFSymbols.framework/CoreGlyphs.bundle/Assets.car"
        self.assertTrue(assets.is_file(), "extract the SFSymbols resources from tools/firmware/uikit.paths")
        p = subprocess.run([HOST, "--sysroot", SYSROOT, "--timeout-ms", "60000",
                            "--display", "390x844@3", BUILD / "symbol"],
                           capture_output=True, timeout=70)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"system symbol ok\n", b""))

    def offscreen(self, *args, home=None):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, "--timeout-ms", "60000",
                            "--display", "390x844@3", *(["--home", home] if home is not None else []),
                            BUILD / "offscreen", *args],
                           capture_output=True, timeout=70)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        with Image.open(io.BytesIO(p.stdout), formats=["PNG"]) as image:
            self.assertEqual(image.size, (64, 64))
            return image.convert("RGBA"), p.stdout

    def test_uikit_image(self):
        expected, page = self.offscreen()
        with tempfile.TemporaryDirectory() as home:
            (Path(home) / "page.png").write_bytes(page)
            actual, png = self.offscreen("image", home=home)
        self.assertEqual(actual.tobytes(), expected.tobytes())
        (BUILD / "uikit-image.png").write_bytes(png)

    def test_uikit_views(self):
        actual, png = self.offscreen("views")
        red_area = 0
        for y in range(actual.height):
            for x in range(actual.width):
                r, g, b, a = actual.getpixel((x, y))
                self.assertEqual((g, a, r + b), (0, 255, 255))
                dx = max(0, abs(x + .5 - 24) - 10)
                dy = max(0, abs(y + .5 - 24) - 10)
                distance = math.hypot(dx, dy)
                if distance < 5 or distance > 7:
                    self.assertEqual(r, 255 if distance < 5 else 0, (x, y))
                red_area += r / 255
        self.assertAlmostEqual(red_area, 32 ** 2 - (4 - math.pi) * 6 ** 2, delta=6)
        (BUILD / "views.png").write_bytes(png)

    def test_system_font_fallback(self):
        image, png = self.offscreen("text")
        alpha = image.getchannel("A")
        first = alpha.crop((0, 0, 64, 32))
        second = alpha.crop((0, 32, 64, 64))
        # Check both for ink and for distinct glyphs. A pair of identical
        # LastResort replacement boxes would satisfy a nonempty test alone.
        self.assertIsNotNone(first.getbbox())
        self.assertIsNotNone(second.getbbox())
        self.assertIsNotNone(ImageChops.difference(first, second).getbbox())
        (BUILD / "uikit-text.png").write_bytes(png)

    def test_uikit_offscreen(self):
        actual, png = self.offscreen()
        green_area = 0
        for y in range(actual.height):
            for x in range(actual.width):
                r, g, b, a = actual.getpixel((x, y))
                self.assertEqual(a, 255)
                distance = math.hypot(x + .5 - 38, y + .5 - 38)
                if distance < 21:
                    self.assertEqual((r, g, b), (0, 255, 0))
                elif distance > 23:
                    rect = 8 <= x < 40 and 8 <= y < 40
                    self.assertEqual((r, g, b), (255, 0, 0) if rect else (0, 0, 255))
                green_area += g / 255
        # UIBezierPath flattens the oval to segments before rasterizing it.
        ideal = math.pi * 22 ** 2
        self.assertAlmostEqual(green_area, ideal, delta=ideal * .01)
        (BUILD / "uikit.png").write_bytes(png)

    def test_render_displays(self):
        runner = [HOST, "--sysroot", SYSROOT]
        p = subprocess.run([*runner, BUILD / "cas"], capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (2, b"", b""))
        args = [*runner, "--display", "393x852@3", BUILD / "cas"]
        for geometry, width, height in [("393x852@3", 1179, 2556), ("360x780", 360, 780)]:
            info = subprocess.run([*runner, "--display", geometry, BUILD / "cas", "info",
                                   str(width), str(height)], capture_output=True, timeout=20)
            self.assertEqual((info.returncode, info.stderr), (0, b""))
        p = subprocess.run(args, capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        self.assertEqual(plistlib.loads(p.stdout), [
            {"kCADisplayName": "LCD", "kCADisplayDeviceName": "LCD", "kCADisplayId": 1}
        ])
        p = subprocess.run([*args, "unmap"], capture_output=True, timeout=20)
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"UC_ERR_READ_UNMAPPED", p.stderr)

    def test_run_loop(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "runloop"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"runloop ok\n", b""))

    def test_trampoline(self):
        dylib = SYSROOT / "usr/lib/libobjc-trampolines.dylib"
        if not dylib.is_file():
            self.skipTest("requires " + str(dylib))
        subprocess.run([BUILD / "codesign.exe", dylib], check=True, timeout=10)
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "trampoline"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"trampoline 42\n", b""))

    def test_display(self):
        runner = [HOST, "--sysroot", SYSROOT]
        for spec, expected in (("390x844@3", (390, 844, 3)), ("1024x768@1.25", (1024, 768, 1.25))):
            with self.subTest(display=spec):
                p = subprocess.run([*runner, "--display", spec, BUILD / "display"],
                                   capture_output=True, timeout=20)
                self.assertEqual((p.returncode, p.stderr), (0, b""))
                self.assertEqual(struct.unpack("<4f", p.stdout)[:3], expected)
        p = subprocess.run([*runner, BUILD / "display"], capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (1, b"", b""))

    def test_coregraphics(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "graphics"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        side, radius = 128, 48
        self.assertEqual(len(p.stdout), side * side * 4)
        coverage = 0
        partial = 0
        for i, (b, g, r, a) in enumerate(struct.iter_unpack("4B", p.stdout)):
            self.assertEqual((g, a), (0, 255))
            self.assertAlmostEqual(b + r, 255, delta=1)
            y, x = divmod(i, side)
            distance = math.hypot(x + .5 - side / 2, y + .5 - side / 2)
            if abs(distance - radius) > 1:
                self.assertEqual(r, 255 if distance < radius else 0, (x, y))
            coverage += r / 255
            partial += 0 < r < 255
        self.assertGreater(partial, 0)
        self.assertAlmostEqual(coverage, math.pi * radius ** 2, delta=10)
        # A top-down, uncompressed 32-bit BMP carries the original BGRA bytes.
        header = struct.pack("<2sIHHIIiiHHIIIIII", b"BM", 54 + len(p.stdout), 0, 0, 54,
                             40, side, -side, 1, 32, 0, len(p.stdout), 0, 0, 0, 0)
        (BUILD / "coregraphics.bmp").write_bytes(header + p.stdout)

    def test_dispatch(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "dispatch"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dispatch ok\n", b""))

    def test_pthread_create_join(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, "--trace", BUILD / "pthread"],
                           capture_output=True, timeout=25)
        self.assertEqual((p.returncode, p.stdout), (0, b"pthread ok\n"), p.stderr[-1500:])
        self.assertEqual(p.stderr.count(b"bsdthread_create[360]"), 42)
        self.assertEqual(p.stderr.count(b"bsdthread_terminate[361]"), 42)
        ports = re.findall(rb"pthread=\d+ port=([0-9a-f]+)", p.stderr)
        self.assertEqual(len(set(ports)), 42)

    def test_firstfit_mutex(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, "--trace", BUILD / "mutex"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout), (0, b""), p.stderr[-1024:])
        # A successful lock alone could use ulock or avoid contention entirely.
        # The first waiter resumes with generation 0x100 and the E and K bits.
        events = b"\n".join(line for line in p.stderr.splitlines()
                            if b"psynch_mutex" in line or line.startswith(b"resumed thread="))
        self.assertRegex(events, rb"(?s)psynch_mutexwait\[301\] (\w+) [^\n]* -> waiting thread=(\d+)\n"
                                 rb".*?psynch_mutexdrop\[302\] \1 [^\n]* -> 0\n"
                                 rb".*?resumed thread=\2 -> 103(?:\n|$)")

    def test_exclusive_store_after_switch(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "exclusive"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_pthread_condition(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, "--trace", BUILD / "condition"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout), (0, b"condition ok\n"), p.stderr[-1024:])
        blocked = [line for line in p.stderr.splitlines()
                   if b"psynch_cvwait[305]" in line and b" -> waiting thread=" in line]
        self.assertEqual(len({line.split(b"thread=")[1] for line in blocked}), 4)
        self.assertIn(b"psynch_cvsignal[304]", p.stderr)
        self.assertIn(b"psynch_cvbroad[303]", p.stderr)
        self.assertIn(b"resumed thread=1 -> errno 3c", p.stderr)

    def test_dispatch_after(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "after"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"after ok\n", b""))

    def test_foundation(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "foundation", "Straße 你好"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, "STRASSE 你好\n".encode(), b""))

    def test_foundation_listing(self):
        with tempfile.TemporaryDirectory() as home:
            folder = Path(home) / "Documents/Local/Sample"
            folder.mkdir(parents=True)
            (folder / "Chapter 1.cbz").write_bytes(b"test")
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", home, BUILD / "listing"],
                               capture_output=True, timeout=30)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"listing ok\n", b""))

    def test_mobile_account(self):
        with tempfile.TemporaryDirectory() as home:
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--home", home, BUILD / "account"],
                               capture_output=True, timeout=30)
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
            self.assertEqual(list(Path(home).iterdir()), [])

    def test_system_arenas(self):
        p = subprocess.run([HOST, "--sysroot", SYSROOT, BUILD / "arenas"], capture_output=True, timeout=30)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_system_libraries(self):
        runner = [HOST, "--sysroot", SYSROOT]
        p = subprocess.run([*runner, BUILD / "system"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"IUWPProbe 42 - -\n", b""))
        with tempfile.TemporaryDirectory() as home:
            p = subprocess.run([*runner, "--home", home, BUILD / "system", "你好"],
                               capture_output=True, timeout=15)
            self.assertEqual((p.returncode, p.stdout, p.stderr),
                             (0, "IUWPProbe 42 /Data 你好\n".encode(), b""))

    def test_installed_bundle(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ipa = folder / "bundle.ipa"
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", folder / "apps"]
            for identifier in ("org.iuwp.first", "org.iuwp.second"):
                with self.subTest(identifier=identifier):
                    package(ipa, identifier, image=(BUILD / "bundle").read_bytes())
                    subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
                    p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, identifier],
                                       capture_output=True, timeout=20)
                    self.assertEqual((p.returncode, p.stdout, p.stderr), (0, f"{identifier}\n/App\n".encode(), b""))

    def test_installed_urlsession(self):
        from network import json_server

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ipa = folder / "Session.ipa"
            identifier = "org.iuwp.urlsession"
            package(ipa, identifier, image=(BUILD / "urlsession").read_bytes())
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", folder / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True, timeout=20)
            with json_server(session=True, named=True) as port:
                p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, "--network", "loopback", identifier, port, "localhost"],
                                   capture_output=True, timeout=30)
                self.assertEqual((p.returncode, p.stdout), (0, b"urlsession ok\n"), p.stderr[-1500:])

    def test_installed_stream(self):
        from network import json_server

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ipa = folder / "Stream.ipa"
            identifier = "org.iuwp.stream"
            package(ipa, identifier, image=(BUILD / "stream").read_bytes())
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", folder / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True, timeout=20)
            # A one-off grant must not leak to the next launch. Exit 2 is
            # stream.m's socket creation failure before any connect attempt.
            with json_server() as port:
                for mode, expected in (([], 2), (["--network", "loopback"], 0), ([], 2)):
                    p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, *mode, identifier, port],
                                       capture_output=True, timeout=30)
                    self.assertEqual((p.returncode, p.stdout),
                                     (expected, b"" if expected else b"stream ok\n"), p.stderr[-1024:])

    def test_installed_ipa(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ipa = folder / "counter.ipa"
            package(ipa)
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", folder / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
            for i in (1, 2):
                p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, "org.iuwp.counter"],
                                   capture_output=True, timeout=15)
                self.assertEqual((p.returncode, p.stdout, p.stderr),
                                 (0, f"启动次数 {i}\n".encode(), b""))


if __name__ == "__main__":
    SYSROOT = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
