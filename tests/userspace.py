"""Check iOS userspace startup through launchd importing the SpringBoard service."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.ipa import default_host, upstream


def executable_uuids(path):
    """Read LC_UUID from each validated ARM64 slice of the supplied executable."""
    identifiers = []
    with path.open("rb") as image:
        for offset, size in upstream.check_executable(image, path.stat().st_size):
            end = offset + size
            count, = struct.unpack("<I", upstream.read_at(image, offset + 16, 4, end))
            offset += 32
            for _ in range(count):
                kind, length = struct.unpack("<II", upstream.read_at(image, offset, 8, end))
                if kind == 0x1B and length == 24:
                    identifiers.append(str(UUID(bytes=upstream.read_at(image, offset + 8, 16, end))))
                    break
                offset += length
    if not identifiers:
        raise ValueError(f"Missing LC_UUID in {path}")
    return identifiers


def check_startup(trace, identifiers):
    milestones = [
        ("guest PID 1", r"getpid\[20\] -> 1\b"),
        ("firmware executable", r"stat64\[338\].* path=/sbin/launchd -> 0\b"),
        ("launchd identity", r"com\.apple\.xpc\.launchd\|.*hello, launchd UUID: (?i:" +
         "|".join(map(re.escape, identifiers)) + r")\b"),
        ("task bootstrap port", r"mig=3410 .* kr=0 -> 0\b"),
        ("system domain", r"com\.apple\.xpc\.launchd\|.*\(system\) <Notice>: created\b"),
        ("host special port", r"mig=413 .* kr=0 -> 0\b"),
        ("suspended fsck", r"posix_spawn\[244\].* path=/sbin/fsck .* pid=\d+ host-pid=\d+ suspended=1 -> 0\b"),
        ("child signing identity", r"csops\[169\] [0-9a-f]+ b .* -> 0\b"),
        ("fsck exit", r"exit\[1\] 0 -> 0\b"),
        ("mount phase", r"\(mount-phase-1\) <Notice>: Doing boot task"),
        ("suspended mount", r"posix_spawn\[244\].* path=/sbin/mount .* pid=\d+ host-pid=\d+ suspended=1 -> 0\b"),
        ("first mount exit", r"exit\[1\] 0 -> 0\b"),
        ("second mount phase", r"\(mount-phase-2\) <Notice>: Doing boot task"),
        ("mount image replacement", r"execve\[59\].* path=/System/Library/Filesystems/apfs\.fs/apfs_boot_util -> 0\b"),
        ("second mount exit", r"exit\[1\] 0 -> 0\b"),
        ("data volume initialization", r"\(init-with-data-volume\) <Notice>: Doing boot task"),
        ("Jetsam profile", r"open\[5\].* path=/System/Library/LaunchDaemons/com\.apple\.jetsamproperties\.[^. /]+\.plist -> [0-9a-f]+$"),
        ("FIPS process", r"posix_spawn\[244\].* path=/usr/libexec/cc_fips_test .* pid=\d+ host-pid=\d+ suspended=1 -> 0\b"),
        ("corecrypto self-test", r"FIPSPOST_USER .*all tests PASSED"),
        ("FIPS exit", r"exit\[1\] 0 -> 0\b"),
        ("directory cleanup", r"posix_spawn\[244\].* path=/usr/libexec/dirs_cleaner .*system-service-image-category=1 ipc=boot-copy port=[0-9a-f]+ task=\d+ pid=\d+ host-pid=\d+ suspended=1 -> 0\b"),
        ("cleaner exit", r"exit\[1\] 0 -> 0\b"),
        ("launchd configuration", r"open\[5\].* path=/System/Library/xpc/launchd\.plist -> [0-9a-f]+$"),
        ("shared memory entry", r"memory-entry=.*permission=400043 mig=4817 .* kr=0 -> 0\b"),
        ("registered entry spawn", r"posix_spawn\[244\].* path=/usr/libexec/launchd_cache_loader .*spawn-registered-memory=[0-9a-f]+ .*host-pid=\d+ suspended=1 -> 0\b"),
        ("child memory entry", r"registered-memory=[0-9a-f]+ length=[0-9a-f]+"),
        ("configuration signature", r"open\[5\].* path=/System/Library/xpc/launchd\.plist\.sig -> [0-9a-f]+$"),
        ("AMFI trust cache query", r"mig=2865 .* arg0=6 arg1=1 kr=0 -> 0\b"),
        ("detached signature verification", r"fcntl\[92\].* verified-detached=[1-9]\d* -> 0\b"),
        ("configuration loader exit", r"exit\[1\] 0 -> 0\b"),
        ("guest accounts", r"open_nocancel\[398\].* path=/etc/master\.passwd -> [0-9a-f]+$"),
        ("early boot completion", r"\(boot\) <Notice>: Early boot complete\. Continuing system boot\."),
        ("user domain", r"\(user/\d+\) <Notice>: created"),
        ("SpringBoard executable access", r"access\[33\].* 1 path=/System/Library/CoreServices/SpringBoard\.app/SpringBoard -> 0\b"),
        ("SpringBoard direct launch policy", r"\(user/\d+/com\.apple\.SpringBoard\) <Notice>: service will attempt to elide xpcproxy"),
        ("resource coalition", r"coalition\[458\] 1 .* -> 0\b"),
        ("logical write limit", r"coalition_ledger\[532\] 1 .* -> 0\b"),
        ("jetsam coalition", r"coalition\[458\] 1 .* -> 0\b"),
        ("coalition name", r"coalition_info\[459\] 2 .* -> 0\b"),
        ("system service proxy", r"posix_spawn\[244\].* path=/usr/libexec/xpcproxy .*system-service-image-category=3 ipc=boot-copy port=[0-9a-f]+ task=\d+ pid=\d+ host-pid=\d+ suspended=0 -> 0\b"),
        ("direct SpringBoard spawn request", r"posix_spawn\[244\].* path=/System/Library/CoreServices/SpringBoard\.app/SpringBoard spawn-attr="),
    ]
    lines = iter(trace.splitlines())
    for label, pattern in milestones:
        match = re.compile(pattern)
        line = next((line for line in lines if match.search(line)), None)
        if line is None:
            raise ValueError(f"Missing startup evidence for {label}")
        print(f"Observed {label}")
    if "Skipping fsck on OS container" in trace:
        print("The guest skipped the OS container check.")


def main():
    # Interleaved worker diagnostics can contain undecodable bytes. Keep
    # reporting the boot outcome even on a legacy Windows console code page.
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--system-data", type=Path)
    parser.add_argument("--timeout-ms", type=int, default=30000)
    parser.add_argument("--instruction-limit", type=int, default=2_000_000_000)
    parser.add_argument("--require-clean-exit", action="store_true",
                        help="Also fail if the runtime exits with nonzero status after the milestone")
    args = parser.parse_args()
    if args.timeout_ms <= 0:
        parser.error("--timeout-ms must be positive")
    if args.instruction_limit <= 0:
        parser.error("--instruction-limit must be positive")
    try:
        identifiers = executable_uuids(args.sysroot / "sbin/launchd")
        data = ["--system-data", args.system_data] if args.system_data else []
        run = subprocess.run([args.host, "--boot", "--sysroot", args.sysroot, *data, "--trace",
                              "--timeout-ms", str(args.timeout_ms), "--instruction-limit", str(args.instruction_limit)], capture_output=True,
                             timeout=args.timeout_ms / 1000 + 10)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
    trace = run.stderr.decode("utf-8", errors="replace")
    print(f"Runtime exit code {run.returncode}")
    try:
        check_startup(trace, identifiers)
    except ValueError as error:
        print(trace[-1500:], file=sys.stderr)
        print(error, file=sys.stderr)
        return 1
    print("Early startup checkpoint reached.")
    for line in trace.splitlines():
        if "<Emergency>" in line:
            print(line[line.index("<Emergency>"):])
        elif line.startswith(("iuwp:", "system child:")):
            print(line)
    if run.returncode:
        print("Runtime stopped with an error. Full userspace boot is unverified.")
        if args.require_clean_exit:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
