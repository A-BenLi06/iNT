"""Check both Windows ARM64 hosts and run the same fixtures on real ARM64."""
import ctypes
from pathlib import Path
import struct
import subprocess

BUILD = Path(__file__).resolve().parents[1] / "build"
TRANSLATED = BUILD / "iuwp-arm64.exe"
NATIVE = BUILD / "iuwp-native-arm64.exe"


def check_pe(exe):
    pe = exe.read_bytes()
    offset, = struct.unpack_from("<I", pe, 0x3c)
    if struct.unpack_from("<4sH", pe, offset) != (b"PE\0\0", 0xaa64):
        raise RuntimeError(f"{exe.name} is not an ARM64 PE")
    if b"unicorn.dll\0" in pe.lower():
        raise RuntimeError(f"{exe.name} must be independent of the x64 Unicorn DLL")
    print(f"ARM64 PE checked: {exe.name}")


def check_guest(exe):
    for guest, args, expected in [
        ("hello", ["two words", "123"], (42, b"Hello from ARM64 iOS!\ntwo words\n123\n", b"")),
        ("memory", [], (17, b"AB", b"ok\n")),
        ("machvm", [], (0, b"MVM", b"")),
        ("ports", [], (0, b"ipc ok\n", b"")),
    ]:
        proc = subprocess.run([exe, BUILD / guest, *args], capture_output=True, timeout=15)
        actual = proc.returncode, proc.stdout, proc.stderr
        if actual != expected:
            raise RuntimeError(f"{guest}: expected {expected!r}, got {actual!r}")
        print(f"{exe.name} {guest}: exit={proc.returncode}, output={proc.stdout!r}")


def main():
    for exe in (TRANSLATED, NATIVE):
        check_pe(exe)
    info = ctypes.create_string_buffer(64)
    ctypes.windll.kernel32.GetNativeSystemInfo(info)
    if struct.unpack_from("<H", info.raw)[0] != 12:  # PROCESSOR_ARCHITECTURE_ARM64
        print("Execution skipped on non-ARM64 host.")
        return
    for exe in (TRANSLATED, NATIVE):
        check_guest(exe)


if __name__ == "__main__":
    main()
