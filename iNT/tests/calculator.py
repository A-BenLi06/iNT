"""Exercise the maintained Calculator IPA through an isolated Win32 window."""

import argparse
import json
from pathlib import Path
import plistlib
import tempfile

from PIL import ImageChops

from ipa import HOST, launcher
from lifecycle import desktop_window, isolated_desktop
from parallel_apps import installed_command, verified_releases, visible


def frame(window):
    return window.client_image().resize((390, 844))


def digits(image):
    return image.crop((225, 225, 375, 360)).convert("L").point(lambda value: 255 if value < 100 else 0)


def history_visible(image):
    # The maintained build draws the result in orange under the expression.
    return any(r > 200 and 80 < g < 200 and b < 80
               for r, g, b in image.crop((12, 122, 75, 157)).get_flattened_data())


def exercise(options):
    def record(name, image):
        if options.evidence:
            image.save(options.evidence / f"{name}.png")

    if options.evidence:
        options.evidence.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="int-calculator-") as temp, isolated_desktop() as desktop:
        work = Path(temp)
        [(label, identifier, expected)] = verified_releases("calculator")
        command = installed_command(options, work, label, identifier, options.ipa, expected)
        with desktop_window(command, work, desktop=desktop) as app:
            app.marker(b"frame submitted")
            app.wait(lambda: visible(app), "visible calculator", timeout=40)
            before = digits(frame(app))
            app.click(.377, .825)  # 2
            app.wait(lambda: ImageChops.difference(before, digits(frame(app))).getbbox(), "digit 2", timeout=30)
            before = digits(frame(app))
            app.click(.862, .825)  # +
            app.click(.618, .825)  # 3
            app.wait(lambda: ImageChops.difference(before, digits(frame(app))).getbbox(), "digit 3", timeout=30)
            before = digits(frame(app))
            app.click(.862, .936)  # =
            app.wait(lambda: ImageChops.difference(before, digits(frame(app))).getbbox(), "result", timeout=30)
            record("calculator-window-result", frame(app))
            first_pid = app.process.pid
            app.close()

        home = launcher.prepare_data(launcher.location(work / "apps", identifier))
        preferences = plistlib.loads((home / f"Library/Preferences/{identifier}.plist").read_bytes())
        history = json.loads(preferences["calculationHistory.v1"])
        observed = [(item["expression"], item["result"], item["value"]) for item in history]
        if observed != [("2 + 3", "5", 5)]:
            raise AssertionError(f"unexpected calculation history: {observed}")

        with desktop_window(command, work, desktop=desktop) as app:
            if app.process.pid == first_pid:
                raise AssertionError("expected a new calculator process")
            app.marker(b"frame submitted")
            app.wait(lambda: visible(app), "visible reopened calculator", timeout=40)
            app.click(.092, .036)  # History
            app.wait(lambda: history_visible(frame(app)), "persisted history row", timeout=40)
            record("calculator-window-history", frame(app))
            app.close()
            print(f"Calculator verified 2 + 3 = 5 with Windows PIDs {first_pid} and {app.process.pid}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--evidence", type=Path)
    exercise(parser.parse_args())
