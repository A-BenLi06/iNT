"""Offline audit of https://github.com/ish-app/ish/releases/tag/builds/494.

Run tests/ish.py .cache/sysroot .cache/p1/iSH-494.ipa. No installation,
network, execution or extraction. The hash pins our observed release asset.
CodeDirectory consistency is not a certificate or provisioning trust check.
"""
import argparse
from hashlib import sha256
from io import BytesIO
import mmap
from pathlib import Path
import plistlib
import struct
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.ipa import group_hints, upstream


SHA256 = "74b22a209340c5dc6e94975d8c07e4814ae2299dfe0b62cfa22640090d80f36c"


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def cache_images(sysroot):
    # Same primary dyld_v1 index as SharedCache::indexNames. This check
    # deliberately reports direct names only, without guessing path aliases.
    cache = next((p for p in sysroot.rglob("dyld_shared_cache_arm64*")
                  if p.name in ("dyld_shared_cache_arm64", "dyld_shared_cache_arm64e")), None)
    require(cache, "missing main dyld shared cache")
    with cache.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
        offset, count = struct.unpack_from("<II", data, 0x1c0)
        require(data[:7] == b"dyld_v1" and 0 < count <= 65536 and offset + count * 32 <= len(data),
                "invalid dyld image index")
        names = set()
        for index in range(count):
            path, = struct.unpack_from("<I", data, offset + index * 32 + 24)
            end = data.find(b"\0", path, path + 1024)
            require(end > path and data[path] == 47, "invalid dyld image name")
            names.add(data[path:end].decode())
        return names


def commands(image):
    count, size = struct.unpack_from("<II", image, 16)
    at, end = 32, 32 + size
    require(end <= len(image), "truncated load commands")
    for _ in range(count):
        command, length = struct.unpack_from("<II", image, at)
        require(8 <= length <= end - at, "invalid command size")
        yield command, image[at:at + length]
        at += length
    require(at == end, "load command size mismatch")


def verify_directory(image, signature, member):
    # The pinned thin binary uses a single SHA-256 directory, 4 KiB pages.
    start, size = struct.unpack_from("<II", signature, 8)
    blob = image[start:start + size]
    magic, length, count = struct.unpack_from(">III", blob)
    require(magic == 0xfade0cc0 and length <= len(blob), "invalid signature container")
    slots = {}
    for i in range(count):
        kind, at = struct.unpack_from(">II", blob, 12 + 8 * i)
        n, = struct.unpack_from(">I", blob, at + 4)
        require(8 <= n <= length - at, "bad signature slot")
        slots[kind] = blob[at:at + n]
    directory = slots[0]
    offset, _, special, pages, limit, width, algorithm, _, shift = struct.unpack_from(">5I4B", directory, 16)
    require((width, algorithm, shift, limit) == (32, 2, 12, start) and pages == (limit + 4095) // 4096,
            "unexpected CodeDirectory layout")

    def verify(index, data):
        pos = offset + index * width
        require(-special <= index < pages and directory[pos:pos + width] == sha256(data).digest(),
                f"CodeDirectory mismatch at {index}")

    for i in range(pages):
        verify(i, image[i * 4096:min(limit, (i + 1) * 4096)])
    verify(-1, member("Info.plist"))
    resources = member("_CodeSignature/CodeResources")
    verify(-3, resources)
    for slot in (2, 5, 7):
        verify(-slot, slots[slot])
    files = plistlib.loads(resources)["files2"]
    for path, seal in files.items():
        require(sha256(member(path)).digest() == seal["hash2"], f"resource mismatch: {path}")
    require({"term.html", "term.js", "term.css", "hterm_all.js", "root.tar.gz"} <= files.keys(),
            "terminal or root filesystem missing from resource seal")
    print(f"CodeDirectory: {pages} pages, {len(files)} sealed resources")
    return plistlib.loads(slots[5][8:])


def audit(package, sysroot):
    with package.open("rb") as file:
        raw = file.read(4232682 + 1)
    require(sha256(raw).hexdigest() == SHA256, "expected official iSH.ipa build 494")
    with zipfile.ZipFile(BytesIO(raw)) as archive:
        root, members, info, executable, slices = upstream.preflight(archive)
        require(info["CFBundleIdentifier"] == "app.ish.iSH" and info["CFBundleVersion"] == "494",
                "wrong app or build")
        require(archive.testzip() is None, "bad ZIP CRC")

        def member(name):
            return archive.read(upstream.member(archive, members, root, name, 1))

        image = archive.read(executable)
        require(list(slices) == [(0, len(image))], "expected thin ARM64 executable")
        loads = list(commands(image))
        signature, = (data for cmd, data in loads if cmd == 0x1d)
        entitlements = verify_directory(image, signature, member)
        required = set()
        for cmd, data in loads:
            if cmd in (0xc, 0x8000001f, 0x80000023):
                pos, = struct.unpack_from("<I", data, 8)
                required.add(data[pos:data.index(b"\0", pos)].decode())
        missing = required - cache_images(sysroot)
        print(f"direct dependencies: {len(required) - len(missing)}/{len(required)} in dyld image index")
        require(not missing, f"not indexed: {sorted(missing)}")
        groups = entitlements["com.apple.security.application-groups"]
        require(group_hints(image, *struct.unpack_from("<II", signature, 8)) == groups,
                "application library group choices differ from iSH XML entitlements")
        print("app groups:", ", ".join(groups))
        require(b"loadFileURL:allowingReadAccessToURL:" in image and
                b"hterm_all.js" in member("term.html") and b"webkit.messageHandlers" in member("term.js"),
                "unexpected terminal implementation")
        print("runtime unverified: WKWebView local HTML + JavaScript message handlers, shared storage, shell I/O")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    args = parser.parse_args()
    audit(args.ipa, args.sysroot)
