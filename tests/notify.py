"""Build the two-role original libnotify probe and optionally verify denied lookup."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

from bridge import build_library, ROOT, ZIG

sys.path.insert(0, str(ROOT))
from tools.ipa import clean_session_environment, default_host


def verify_denied(host, sysroot, probe):
    with tempfile.TemporaryDirectory(prefix="int-notify-denied-") as folder:
        result = subprocess.run(
            [host, "--sysroot", sysroot, "--home", folder, "--network", "off",
             "--timeout-ms", "10000", "--trace", probe, "listen", "org.iuwp.test.notify.denied"],
            env=clean_session_environment(), capture_output=True, timeout=15,
        )
    if (result.returncode != 30 or b"register-mach status=9" not in result.stdout.splitlines()
            or b"lookup=com.apple.system.notification_center" not in result.stderr):
        raise RuntimeError(f"unexpected notification lookup outcome {result.returncode}\n"
                           f"{result.stdout[-500:]!r}\n{result.stderr[-2200:]!r}")
    print("Original libnotify reported NOTIFY_STATUS_SERVER_NOT_FOUND after public bootstrap lookup")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-directory", type=Path, default=ROOT / "build/notify/Bundle")
    parser.add_argument("--zig", type=Path, default=ZIG / "zig.exe")
    parser.add_argument("--rust-lld", type=Path)
    parser.add_argument("--sysroot", type=Path, help="use original iOS libraries for the denied control")
    parser.add_argument("--host", type=Path)
    options = parser.parse_args()
    if options.host and not options.sysroot:
        parser.error("--host requires --sysroot")
    source = ROOT / "tests/system"
    build_library("notify", [source / "notify.c"], [source / "libSystem.tbd"], executable=True,
                  output_directory=options.output_directory, zig=options.zig.resolve(),
                  darwin_linker=options.rust_lld.resolve() if options.rust_lld else None)
    if options.sysroot:
        verify_denied((options.host or default_host()).resolve(), options.sysroot.resolve(),
                      options.output_directory.resolve() / "notify")


if __name__ == "__main__":
    main()
