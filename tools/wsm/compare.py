# SPDX-License-Identifier: GPL-3.0-only
"""Compare the same direct-mode ARM64 Mach-O files under both x64 hosts."""
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build"
HOSTS = [BUILD / "iuwp.exe", ROOT / ".cache/wsm-probe/probe.exe"]


def check(name, args=(), code=0, stdout=b"", stderr=b""):
    for host in HOSTS:
        p = subprocess.run([host, BUILD / name, *args], capture_output=True, timeout=20)
        actual = p.returncode, p.stdout, p.stderr
        if actual != (code, stdout, stderr):
            raise RuntimeError(f"{host.name} failed {name}: {actual!r}")
    print(f"Matched {name} (exit {code}, stdout and stderr)")


if __name__ == "__main__":
    check("hello", ("two words", "中文"), 42, "Hello from ARM64 iOS!\ntwo words\n中文\n".encode())
    check("memory", code=17, stdout=b"AB", stderr=b"ok\n")
    check("anonshared", stdout=b"anon shared ok\n")
    check("machvm", stdout=b"MVM")
    check("workinterval")
    check("ports", stdout=b"ipc ok\n")
    for fixture in ("rights", "notifications", "machwait", "portset", "mktimer", "portattrs"):
        check(fixture)
    image = HOSTS[1].with_name("cow")
    original = image.read_bytes()
    check(image)
    if image.read_bytes() != original:
        raise RuntimeError("guest writes changed the backing Mach-O")
