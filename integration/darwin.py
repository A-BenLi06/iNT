"""Run a single, firmware-free ARM64 Mach-O through the iNT and WSM CLIs."""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile


MESSAGE = b"Darwin ARM64\n"
EXIT_STATUS = 37  # Distinguish the guest's exit from a launcher returning success.


def executable():
    """One RX __TEXT segment and LC_MAIN. No SDK, linker or dyld required."""
    svc = 0xD4001001  # svc #0x80
    code = struct.pack(
        "<15I",
        0x92800370,                         # mov x16, #-28 (task_self_trap)
        svc,
        0x34000140,                         # cbz w0, fail
        0xD2800020,                         # mov x0, #1 (stdout)
        0x10000161,                         # adr x1, message (PC + 44)
        0xD2800002 | (len(MESSAGE) << 5),   # mov x2, #length
        0xD2800090,                         # mov x16, #4 (write)
        svc,
        0xF100001F | (len(MESSAGE) << 10),  # cmp x0, #length
        0x54000061,                         # b.ne fail
        0xD2800000 | (EXIT_STATUS << 5),    # mov x0, #status
        0x14000002,                         # b exit
        0xD2800C60,                         # fail: mov x0, #99
        0xD2800030,                         # exit: mov x16, #1
        svc,
    ) + MESSAGE
    header = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 2, 2, 72 + 24, 0, 0)
    entry = len(header) + 72 + 24
    text = struct.pack("<II16s4Q4I", 0x19, 72, b"__TEXT", 0x100000000, 16384,
                       0, entry + len(code), 5, 5, 0, 0)
    main = struct.pack("<IIQQ", 0x80000028, 24, entry, 0)
    return header + text + main + code


def check(label, command, runtime, env, *, reject=False):
    result = subprocess.run(command, cwd=runtime, env=env, stdin=subprocess.DEVNULL,
                            capture_output=True, timeout=30)
    if reject:
        ok = result.returncode in (1, 125) and not result.stdout and b"ARM64" in result.stderr
    else:
        ok = result.returncode == EXIT_STATUS and result.stdout == MESSAGE and not result.stderr
    if not ok:
        raise SystemExit(f"{label} failed for {command[-1]!s} (exit {result.returncode})\n"
                         f"stdout={result.stdout!r}\nstderr={result.stderr!r}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iuwp", type=Path)
    parser.add_argument("wsm", type=Path)
    parser.add_argument("--launcher", type=Path, help="also check routing through the workspace launcher")
    args = parser.parse_args()
    for host in (args.iuwp, args.wsm):
        if not host.is_file():
            parser.error(f"missing host {host}")
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("WSM_", "IUWP_", "DYLD_"))}
    with tempfile.TemporaryDirectory(prefix="darwin-") as folder:
        runtime = Path(folder)
        (runtime / "cache").mkdir()
        binaries = runtime / "rootfs" / "bin"
        binaries.mkdir(parents=True)
        image = executable()
        # Keep the payload identical, but mark the second image as x86_64.
        foreign = image[:4] + struct.pack("<I", 0x01000007) + image[8:]
        for name, payload, reject in (("probe", image, False), ("foreign", foreign, True)):
            path = binaries / name
            path.write_bytes(payload)
            check("iNT", [args.iuwp.resolve(), path], runtime, env, reject=reject)
            check("WSM", [args.wsm.resolve(), "run", "--runtime", runtime, "--", f"/bin/{name}"],
                  runtime, env, reject=reject)
            if args.launcher:
                launch = ["pwsh", "-NoProfile", "-File", args.launcher.resolve()]
                # A new session must not attach to a parent's private worker.
                inherited = dict(env, WSM_SESSION="invalid-test-session", WSM_PHASE5="1")
                check("ios launcher", [*launch, "ios", path], runtime, inherited, reject=reject)
                check("macos launcher", [*launch, "macos", "run", "--runtime", runtime,
                                         "--", f"/bin/{name}"], runtime, inherited, reject=reject)
    print(f"iNT and WSM passed ARM64 task_self, write, exit({EXIT_STATUS}) and x86_64 rejection")


if __name__ == "__main__":
    main()
