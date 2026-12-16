"""Verify the cross-compiled PE and run trusted guest fixtures on Windows ARM64."""
import ctypes
from pathlib import Path
import struct
import subprocess

BUILD = Path(__file__).resolve().parents[1] / "build"
EXE = BUILD / "iuwp-arm64.exe"


def main():
    pe = EXE.read_bytes()
    offset, = struct.unpack_from("<I", pe, 0x3c)
    if struct.unpack_from("<4sH", pe, offset) != (b"PE\0\0", 0xaa64):
        raise RuntimeError("expected ARM64 PE")
    info = ctypes.create_string_buffer(64)
    ctypes.windll.kernel32.GetNativeSystemInfo(info)
    if struct.unpack_from("<H", info.raw)[0] != 12:  # PROCESSOR_ARCHITECTURE_ARM64
        print("ARM64 PE checked. Native execution skipped on non-ARM64 host.")
        return
    for guest, args, expected in [
        ("hello", ["two words", "123"], (42, b"Hello from ARM64 iOS!\ntwo words\n123\n", b"")),
        ("memory", [], (17, b"AB", b"ok\n")),
        ("machvm", [], (0, b"MVM", b"")),
        ("ports", [], (0, b"ipc ok\n", b"")),
    ]:
        proc = subprocess.run([EXE, BUILD / guest, *args], capture_output=True, timeout=15)
        actual = proc.returncode, proc.stdout, proc.stderr
        if actual != expected:
            raise RuntimeError(f"{guest}: expected {expected!r}, got {actual!r}")
        print(f"Native ARM64 {guest}: exit={proc.returncode}, output={proc.stdout!r}")


if __name__ == "__main__":
    main()
