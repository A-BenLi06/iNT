"""Build the ARM64 probe and check both X3 modes against real 24C69."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
OUT = ROOT / "build/arch-bridge"


def build_probe():
    zig = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
    subprocess.run([zig, "cc", "-target", "aarch64-ios", "-c", "-O2", "-ffreestanding",
                    "-mno-red-zone", "-fno-stack-protector", "-Itests/guest", HERE / "probe.c",
                    "-o", OUT / "probe.o"], cwd=ROOT, check=True)
    linker = shutil.which("ld64.lld")
    command = [linker] if linker else [ROOT / ".cache/rust-lld.exe", "-flavor", "darwin"]
    subprocess.run([*command, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-adhoc_codesign", "-o", OUT / "probe", "-e", "_main",
                    OUT / "probe.o", "tests/system/libSystem.tbd", HERE / "platform.tbd"],
                   cwd=ROOT, check=True)


def check(sysroot, mode, arg, error=None):
    command = [OUT / "x3.exe", "--sysroot", sysroot]
    if error:
        command.append("--trace")
    command.extend([OUT / "probe", arg])
    result = subprocess.run(command, capture_output=True, text=True, timeout=30,
                            env=dict(os.environ, INT_EXPERIMENT_X3=mode))
    if result.returncode != (125 if error else 0) or (error and error not in result.stderr):
        raise AssertionError(f"unexpected result for {command}: {result.stderr[-500:]}")
    rows = [line for line in result.stderr.splitlines() if line.startswith("X3 ")]
    if len(rows) != int(mode):
        raise AssertionError("incorrect bridge activation or firmware mismatch")
    pc = None
    if error:
        stop = re.search(r"stop pc=([a-f0-9]+) ", result.stderr)
        if not stop:
            raise AssertionError("missing ARM fault PC")
        pc = stop[1]
    print(f"{arg} bridge={mode} exit={result.returncode} {error or 'OK'} pc={pc} {' '.join(rows)}")
    counts = {k: int(v) for line in rows for k, v in (s.split("=") for s in line.split()[1:])}
    return counts, pc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    args = parser.parse_args()
    build_probe()
    faults = {}
    for mode in ("0", "1"):
        startup, _ = check(args.sysroot, mode, "none")
        copied, _ = check(args.sysroot, mode, "move")
        if copied:
            if (copied["copied"] - startup["copied"] != 6 or
                    copied["bytes"] - startup["bytes"] != 256 + 257 + 513 * 2 + 16384 * 2):
                raise AssertionError("expected six bridged copies above the startup control")
        for operation, access in (("r", "READ"), ("w", "WRITE")):
            for kind, suffix in (("-hole", "UNMAPPED"), ("-prot", "PROT")):
                error = f"UC_ERR_{access}_{suffix}"
                row, pc = check(args.sysroot, mode, operation + kind, error)
                if faults.setdefault(error, pc) != pc:
                    raise AssertionError(f"{error} moved to a different guest PC")
                if row and row["unsafe"] <= startup["unsafe"]:
                    raise AssertionError("unsafe call did not fall through to guest")


if __name__ == "__main__":
    main()
