import _winapi
import argparse
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import tempfile

from PIL import ImageChops

from aidoku import InstalledAidoku
from ipa import HOST, ROOT, launcher
from lifecycle import desktop_window, isolated_desktop

def verified_releases(*labels):
    index = json.loads((ROOT / "docs/compatibility.json").read_text(encoding="utf-8"))["apps"]
    return [(label, index[label]["bundle_id"], index[label]["ipa_sha256"]) for label in labels]



def installed_command(options, work, label, identifier, archive, expected):
    with archive.open("rb") as source:
        if hashlib.file_digest(source, "sha256").hexdigest() != expected:
            raise ValueError(f"Unexpected release asset for {identifier}")
    library = work / "apps"
    if launcher.install(library, archive, expected_id=identifier):
        raise RuntimeError(f"Installation failed for {identifier}")
    location = launcher.location(library, identifier)
    record, bundle = launcher.installation(location, identifier)
    runtime = work / label / "Runtime"
    runtime.mkdir(parents=True)
    launcher.stage_uikit(bundle, runtime)
    return [options.host.resolve(), "--network", "off", "--bundle-id", identifier, "--display", "390x844",
            "--sysroot", options.sysroot.resolve(), "--home", launcher.prepare_data(location),
            "--uikit-runtime", runtime, "--window", "--timeout-ms", "150000", "--trace",
            bundle / record["executable"]]


def visible(window):
    low, high = window.client_image().convert("L").getextrema()
    return high - low > 80


def exercise(options):
    with ExitStack() as lifetime:
        work = Path(lifetime.enter_context(tempfile.TemporaryDirectory(prefix="int-parallel-apps-")))
        fixtures = verified_releases("aidoku", "utm")
        commands = [installed_command(options, work, label, identifier, archive, expected)
                    for (label, identifier, expected), archive in zip(fixtures, (options.aidoku, options.utm))]
        desktop = lifetime.enter_context(isolated_desktop())
        aidoku, utm = [lifetime.enter_context(desktop_window(command, work / label, desktop=desktop))
                       for command, (label, _, _) in zip(commands, fixtures)]
        for window in (aidoku, utm):
            window.marker(b"frame submitted")
            window.wait(lambda: visible(window), "visible application window", timeout=30)
            if _winapi.WaitForSingleObject(window.process.handle, 0) != _winapi.WAIT_TIMEOUT:
                raise AssertionError("an app exited before the crash test")
        if aidoku.process.pid == utm.process.pid or aidoku.hwnd == utm.hwnd:
            raise AssertionError("expected independent application windows and hosts")

        print(f"parallel Aidoku PID {aidoku.process.pid}, UTM Remote PID {utm.process.pid}", flush=True)
        _winapi.TerminateProcess(utm.process.handle, 23)
        if (_winapi.WaitForSingleObject(utm.process.handle, 5000) != 0
                or _winapi.GetExitCodeProcess(utm.process.handle) != 23):
            raise AssertionError("expected forced UTM Remote exit")

        before = aidoku.client_image().resize((390, 844))
        aidoku.click(.7, .966)
        check = InstalledAidoku()

        def settings():
            frame = aidoku.client_image().resize((390, 844))
            try:
                check.check_tab(frame, 3, "surviving Aidoku Settings")
            except AssertionError:
                return False
            return bool(ImageChops.difference(frame, before).getbbox())

        aidoku.wait(settings, "Aidoku Settings after UTM Remote exit", timeout=75)
        aidoku.close()
        print("Both apps showed windows. Aidoku remained interactive and closed cleanly after the forced exit.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Run two pinned real IPA releases on one isolated Windows desktop.")
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("aidoku", type=Path)
    parser.add_argument("utm", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    exercise(parser.parse_args())
