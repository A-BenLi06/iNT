"""Exercise demand paging against synthetic dyld_v1 mappings."""
import ctypes
import msvcrt
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from hashlib import sha256
from pathlib import Path
from ipa import HOST, package
from ld64 import linker

BUILD = Path(__file__).resolve().parents[1] / "build"
BASE = 0x180000000
PAGE = 16384
SUB_ID = bytes(range(16))


def header(pages, mappings, identifier):
    buf = bytearray(PAGE * pages)
    buf[:16] = b"dyld_v1   arm64\0"
    buf[0x58:0x68] = identifier
    struct.pack_into("<II", buf, 0x10, 0x200, len(mappings))
    struct.pack_into("<QQ", buf, 0xe0, BASE, PAGE * 64)
    struct.pack_into("<II", buf, 0x138, 0x400, len(mappings))
    for i, (addr, n, file_page, slide, prot) in enumerate(mappings):
        struct.pack_into("<QQQII", buf, 0x200 + i * 32, addr, PAGE * n, file_page * PAGE, prot, prot)
        struct.pack_into("<6QII", buf, 0x400 + i * 56, addr, PAGE * n, file_page * PAGE,
                         slide, 28 if slide else 0, 0, prot, prot)
    return buf


def subcache(main, offset, suffix, identifier=SUB_ID):
    struct.pack_into("<II", main, 0x188, 0x600, 1)
    struct.pack_into("<16sQ32s", main, 0x600, identifier, offset, suffix)


def make_sparse(stream):
    handle = ctypes.c_void_p(msvcrt.get_osfhandle(stream.fileno()))
    returned = ctypes.c_uint32()
    # FSCTL_SET_SPARSE, before extending the file.
    if not ctypes.windll.kernel32.DeviceIoControl(handle, 0x900c4, None, 0, None, 0,
                                                 ctypes.byref(returned), None):
        raise ctypes.WinError()


class Cache(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "dyld_shared_cache_arm64"
        self.main = header(1, [(BASE, 1, 0, 0, 1)], bytes(16))
        subcache(self.main, PAGE, b".01.data")
        self.sub = header(3, [(BASE + PAGE, 1, 0, 0, 1), (BASE + 2 * PAGE, 2, 1, 0x800, 3)], SUB_ID)
        struct.pack_into("<IIIIQHH", self.sub, 0x800, 5, PAGE, 2, 0, BASE, 0, 0)
        struct.pack_into("<QQ", self.sub, PAGE, (1 << 52) | 128, 64)
        # IA with address diversity and DA with a constant discriminator.
        struct.pack_into("<QQ", self.sub, PAGE * 2,
                         (1 << 63) | (1 << 52) | (1 << 50) | (0x1357 << 34) | 128,
                         (1 << 63) | (1 << 51) | (0x2468 << 34) | 64)

    def launch(self, *args, image="cache"):
        self.path.write_bytes(self.main)
        Path(str(self.path) + ".01.data").write_bytes(self.sub)
        return subprocess.run([HOST, "--cache", self.path, BUILD / image, *args],
                              capture_output=True, timeout=10)

    def test_executable_remap(self):
        # Use Darwin pages and the virtual TLB for the same cross-page
        # replacement sequence as Runtime.test_executable_remap.
        p = self.launch("x", image="cache-remap")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_revoke_branch_target(self):
        self.main = header(1, [(BASE, 1, 0, 0, 5)], bytes(16))
        subcache(self.main, PAGE, b".01.data")
        self.sub = header(1, [(BASE + PAGE, 1, 0, 0, 5)], SUB_ID)
        struct.pack_into("<I", self.main, 0x1000, 0x14000000 | (PAGE // 4))  # b .+PAGE
        struct.pack_into("<II", self.sub, 0x1000, 0x52800540, 0xd65f03c0)  # mov w0,42 / ret
        p = self.launch("x")
        self.assertEqual(p.returncode, 125, p.stderr)
        self.assertEqual(p.stdout, b"dyld_v1revoked")
        self.assertIn(b"UC_ERR_FETCH_PROT", p.stderr)

    def test_read_and_slide(self):
        for _ in range(2):
            p = self.launch()
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dyld_v1", b""))
            self.assertEqual(Path(str(self.path) + ".01.data").read_bytes(), self.sub)

    def test_permissions(self):
        for case in ("write", "tagged", "revoke", "anonymous"):
            p = self.launch(case)
            self.assertEqual(p.returncode, 125, case)
            self.assertIn(b"UC_ERR_WRITE_PROT", p.stderr, case)
        self.assertIn(b"UC_ERR_READ_UNMAPPED", self.launch("hole").stderr)
        self.assertIn(b"UC_ERR_READ_UNMAPPED", self.launch("unmapped").stderr)

    def test_dynamic_region_and_copy(self):
        struct.pack_into("<QQ", self.main, 0x1f0, 4 * PAGE, PAGE)
        struct.pack_into("<I", self.sub, 0x400 + 48, 3)
        p = self.launch("dynamic")
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        self.assertEqual(Path(str(self.path) + ".01.data").read_bytes(), self.sub)

    def test_lazy_protection(self):
        # Leave almost all of this read-only data mapping sparse. Its logical
        # length alone exceeds the 256 MiB shared-cache residency budget.
        pages = (256 << 20) // PAGE + 4
        size = (1 + pages) * PAGE
        main = header(1, [(BASE, 1, 0, 0, 1), (BASE + PAGE, pages, 1, 0, 1)], bytes(16))
        struct.pack_into("<Q", main, 0xe8, size)
        # Host file offsets are independent of guest addresses. Put the data
        # above 4 GiB to exercise both halves of the positional read.
        file_offset = 1 << 32
        for offset in (0x200 + 32 + 16, 0x400 + 56 + 16):
            struct.pack_into("<Q", main, offset, file_offset)
        last_page = file_offset + (pages - 1) * PAGE
        for offset in (0x200 + 32 + 24, 0x400 + 56 + 48):
            struct.pack_into("<I", main, offset, 3)  # data maxProt = READ | WRITE
        marker = b"lastpage"
        with self.path.open("wb") as stream:
            make_sparse(stream)
            stream.write(main)
            stream.seek(last_page)
            stream.write(marker)
            stream.truncate(last_page + PAGE)
        p = subprocess.run([HOST, "--cache", self.path, BUILD / "cacheprotect"],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
        with self.path.open("rb") as stream:
            stream.seek(last_page)
            self.assertEqual(stream.read(len(marker)), marker)

    def test_permanent_overwrite(self):
        # Include a trailing hole inside the cache's reserved range. All
        # data pages start non-zero, so a lazy reload cannot pass as a reset.
        cache = header(6, [(BASE, 1, 0, 0, 1), (BASE + PAGE, 2, 1, 0, 3),
                           (BASE + 3 * PAGE, 1, 3, 0, 5), (BASE + 4 * PAGE, 2, 4, 0, 3)], bytes(16))
        for i, marker in enumerate(b"12xab", start=1):
            cache[i * PAGE:(i + 1) * PAGE] = bytes([marker]) * PAGE
        self.path.write_bytes(cache)
        p = subprocess.run([HOST, "--cache", self.path, BUILD / "cacheprotect", "permanent"],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
        self.assertEqual(self.path.read_bytes(), cache)

    def test_bad_dynamic_region(self):
        for offset, length in [(PAGE, PAGE), (63 * PAGE, PAGE + 1), (5 * PAGE, 40)]:
            struct.pack_into("<QQ", self.main, 0x1f0, offset, length)
            self.assertIn(b"dynamic region", self.launch().stderr)

    def test_auth_page(self):
        p = self.launch("pac")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(Path(str(self.path) + ".01.data").read_bytes(), self.sub)

    def test_deferred_bad_page(self):
        struct.pack_into("<H", self.sub, 0x81a, PAGE - 4)
        self.assertEqual(self.launch().returncode, 0)
        self.assertIn(b"slide chain", self.launch("pac").stderr)

    def test_uuid(self):
        self.sub[0x58] ^= 1
        self.assertIn(b"UUID mismatch", self.launch().stderr)

    def test_slide_bounds(self):
        struct.pack_into("<H", self.sub, 0x818, PAGE - 4)
        self.assertIn(b"slide chain", self.launch().stderr)

    def test_bad_suffix(self):
        subcache(self.main, PAGE, b"../other")
        self.assertIn(b"subcache suffix", self.launch().stderr)

    def test_truncated_subcache(self):
        self.sub.pop()
        self.assertIn(b"range outside file", self.launch().stderr)


class Media(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        cache = root / "dyld_shared_cache_arm64"
        cache.write_bytes(header(1, [(BASE, 1, 0, 0, 1)], bytes(16)))
        home, app = root / "home", root / "App"
        home.mkdir()
        app.mkdir()
        (app / "media").write_bytes((BUILD / "media").read_bytes())
        self.command = [HOST, "--cache", cache, "--home", home, app / "media"]
        self.resource = app / "resource"
        # The last eight pages are also mapped independently by the guest.
        start = (256 << 20) - 7 * PAGE
        with self.resource.open("wb") as stream:
            make_sparse(stream)
            stream.seek(start)
            stream.write(b"A")
            stream.seek(start + 2 * PAGE - 5)
            stream.write(b"/App/media\0")
            stream.seek(start + 4 * PAGE - 4)
            stream.write(b"coldload")
            stream.seek(start + 7 * PAGE)
            stream.write(b"E")

    def test_read_and_replace(self):
        p = subprocess.run(self.command, capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"coldload", b""))
        with self.resource.open("rb") as stream:
            stream.seek(-7 * PAGE - 1, 2)
            self.assertEqual(stream.read(1), b"A")

    def test_permissions(self):
        for mode, error in [("write", b"UC_ERR_WRITE_PROT"), ("revoke", b"UC_ERR_READ_PROT"),
                            ("hole", b"UC_ERR_READ_UNMAPPED")]:
            with self.subTest(mode=mode):
                p = subprocess.run([*self.command, mode], capture_output=True, timeout=10)
                self.assertEqual(p.returncode, 125, p.stderr)
                self.assertIn(error, p.stderr)

    def test_budget(self):
        p = subprocess.run([HOST, "--trace", *self.command[1:], "budget"], capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (0, b""), p.stderr)
        # Only the last page is read, released and read again after refill.
        marks = [line.strip() for line in p.stderr.splitlines() if b"media_resident=" in line]
        self.assertEqual(marks, [b"media_resident=1 media_reserved=16384"] * 2)


def macho_commands(image):
    count, = struct.unpack_from("<I", image, 16)
    offset = 32
    for _ in range(count):
        kind, size = struct.unpack_from("<II", image, offset)
        yield kind, offset
        offset += size


def fixture_der(tag, value):
    return bytes((tag, len(value))) + value


def fixture_trust(*entries):
    cache = struct.pack("<I16sI", 2, bytes(16), len(entries))
    cache += b"".join(digest + bytes((2, 0, category, 0)) for digest, category in sorted(entries))
    der = fixture_der
    return der(0x30, der(0x16, b"IM4P") + der(0x16, b"trst") + der(0x16, b"1") + der(4, cache))


def fixture_code_directory(image):
    signature = next(at for kind, at in macho_commands(image) if kind == 0x1d)
    start, = struct.unpack_from("<I", image, signature + 8)
    assert struct.unpack_from(">II", image, start + 8) == (1, 0)
    cd_at = start + struct.unpack_from(">I", image, start + 16)[0]
    cd_size, = struct.unpack_from(">I", image, cd_at + 4)
    return signature, start, image[cd_at:cd_at + cd_size]


def signed_fixture_slot(image, slot, magic, payload):
    """Add one synthetic policy slot to an LLD-signed test executable."""
    special_blob = struct.pack(">II", magic, len(payload) + 8) + payload
    signature, start, cd_bytes = fixture_code_directory(image)
    linkedit = next(at for kind, at in macho_commands(image)
                    if kind == 0x19 and image[at + 8:at + 18] == b"__LINKEDIT")
    cd = bytearray(cd_bytes)
    hashes, _, special, pages, limit = struct.unpack_from(">5I", cd, 16)
    assert special == 0 and limit == start and cd[36:38] == b"\x20\x02"
    cd[hashes:hashes] = sha256(special_blob).digest() + bytes((slot - 1) * 32)
    hashes += slot * 32
    struct.pack_into(">I", cd, 4, len(cd))
    struct.pack_into(">I", cd, 16, hashes)
    struct.pack_into(">I", cd, 24, slot)

    blob_size = 28 + len(cd) + len(special_blob)
    prefix = bytearray(image[:start])
    struct.pack_into("<I", prefix, signature + 12, blob_size)
    linkedit_start, = struct.unpack_from("<Q", prefix, linkedit + 40)
    linkedit_size = start + blob_size - linkedit_start
    struct.pack_into("<Q", prefix, linkedit + 32, (linkedit_size + PAGE - 1) & -PAGE)
    struct.pack_into("<Q", prefix, linkedit + 48, linkedit_size)
    page = 1 << cd[39]
    for index in range(pages):
        digest = hashes + index * 32
        cd[digest:digest + 32] = sha256(prefix[index * page:(index + 1) * page]).digest()
    blob = struct.pack(">7I", 0xfade0cc0, blob_size, 2, 0, 28, slot, 28 + len(cd))
    return prefix + blob + cd + special_blob, sha256(cd).digest()[:20]


def critical_spawn_fixture(image, entitled, category=0):
    der = fixture_der
    key = der(0x0c, b"com.apple.private.spawn-panic-crash-behavior")
    pair = der(0x30, key + der(1, b"\xff" if entitled else b"\0"))
    payload = der(0x70, der(2, b"\x01") + der(0xb0, pair))
    signed, digest = signed_fixture_slot(image, 7, 0xfade7172, payload)
    return signed, fixture_trust((digest, category))


def fixture_init_parent(image):
    der = fixture_der

    def pair(key, tag, value):
        return der(0x30, der(0x0c, key) + der(tag, value))

    entries = (pair(b"ccat", 2, b"\0") + pair(b"comp", 2, b"\x01") +
               pair(b"reqs", 0xb0, pair(b"is-kernel-proc", 1, b"\xff")) + pair(b"vers", 2, b"\x01"))
    payload = der(0x70, der(2, b"\x01") + der(0xb0, entries))
    return signed_fixture_slot(image, 9, 0xfade8181, payload)


class SystemRoot(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "系统"
        self.dyld = self.root / "usr/lib/dyld"
        self.dyld.parent.mkdir(parents=True)
        self.dyld.write_bytes((BUILD / "linker-probe").read_bytes())
        self.cache = self.root / "System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64"
        self.cache.parent.mkdir(parents=True)
        self.cache.write_bytes(header(1, [(BASE, 1, 0, 0, 1)], bytes(16)))

    def run_image(self, exe="sysroot", *args):
        return subprocess.run([HOST, "--sysroot", self.root, BUILD / exe, *args],
                              capture_output=True, timeout=10)

    def test_runtime_inspection(self):
        command = [HOST, "--check-system", self.root]
        good = subprocess.run(command, capture_output=True, timeout=10)
        self.assertEqual((good.returncode, good.stderr), (0, b""))
        content = self.cache.read_bytes()
        self.cache.write_bytes(b"invalid cache")
        invalid = subprocess.run(command, capture_output=True, timeout=10)
        self.assertEqual(invalid.returncode, 125)
        self.assertTrue(invalid.stderr)
        self.cache.write_bytes(content)
        self.dyld.unlink()
        incomplete = subprocess.run(command, capture_output=True, timeout=10)
        self.assertEqual(incomplete.returncode, 125)
        self.assertIn(b"missing system interpreter", incomplete.stderr)

    def install_init(self):
        image = self.root / "sbin/launchd"
        image.parent.mkdir()
        image.write_bytes((BUILD / "boot").read_bytes())
        return image

    def test_boot_identity(self):
        image = self.install_init()
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root], capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (0, struct.pack("<q", 1)), p.stderr)
        self.assertEqual(p.stderr, b"console")
        # Running the same file directly must retain the normal app identity.
        p = self.run_image(image)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertGreater(struct.unpack("<q", p.stdout)[0], 1)

    def test_boot_jetsam_profile(self):
        self.install_init()
        folder = self.root / "System/Library/LaunchDaemons"
        folder.mkdir(parents=True)
        for suffix, expected in [("NonUI", b""), ("X42", b"X42\0"), ("Y33", b"")]:
            (folder / f"com.apple.jetsamproperties.{suffix}.plist").touch()
            p = subprocess.run([HOST, "--boot", "--sysroot", self.root], capture_output=True, timeout=10)
            self.assertEqual((p.returncode, p.stdout), (0, expected + struct.pack("<q", 1)), p.stderr)

    def test_boot_system_data(self):
        self.install_init()
        data = self.root.parent / "可写数据"
        data.mkdir()
        original = self.root / "private/var/probe"
        original.parent.mkdir(parents=True)
        original.write_bytes(b"firmware")
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--system-data", data],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (0, b"data" + struct.pack("<q", 1)), p.stderr)
        self.assertEqual((data / "probe").read_bytes(), b"data")
        self.assertEqual(original.read_bytes(), b"firmware")

    def test_system_data_requires_separate_boot_directory(self):
        image = self.install_init()
        folder = self.root.parent / "data"
        folder.mkdir()
        missing = self.root.parent / "missing"
        regular = self.root.parent / "regular"
        regular.write_bytes(b"not a directory")
        for path in (missing, regular, self.root, self.root.parent, self.root / "sbin"):
            with self.subTest(path=path):
                command = [HOST, "--boot", "--sysroot", self.root, "--system-data", path]
                p = subprocess.run(command, capture_output=True, timeout=10)
                self.assertEqual((p.returncode, p.stdout), (125, b""), p.stderr)
        self.assertFalse(missing.exists())
        p = subprocess.run([HOST, "--sysroot", self.root, "--system-data", folder, image],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (125, b""), p.stderr)
        self.assertIn(b"--boot", p.stderr)

    def test_boot_spawns_and_waits_for_child(self):
        image = self.root / "sbin/launchd"
        image.parent.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        image.write_bytes(probe)
        (image.parent / "spawn-child").write_bytes(probe)
        (image.parent / "invalid-child").write_bytes(b"invalid executable")
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--timeout-ms", "10000"],
                           capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"spawn child\nspawn child\n", b""))

        # Keep the Mach-O and signature load command parseable, but damage its
        # SuperBlob. The parent must get ENOEXEC without using a guest PID.
        signed_probe = BUILD / "signed-probe"
        if signed_probe.is_file():
            child = bytearray(signed_probe.read_bytes())
            for kind, offset in macho_commands(child):
                if kind == 0x1D:  # LC_CODE_SIGNATURE
                    signature, = struct.unpack_from("<I", child, offset + 8)
                    child[signature] ^= 1
                    break
            else:
                self.fail("build/signed-probe has no code signature")
            (image.parent / "invalid-child").write_bytes(child)
            p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--trace", "--timeout-ms", "10000"],
                               capture_output=True, timeout=15)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn(b"invalid-system-image-signature -> errno 8", p.stderr)
            self.assertIn(b"unsupported-spawn-policy=launch-type-caller", p.stderr)
            self.assertNotIn(b"system-init=verified kernel-parent", p.stderr)

    def test_boot_spawns_critical_child(self):
        image = self.root / "sbin/launchd"
        image.parent.mkdir()
        (image.parent / "spawn-child").write_bytes((BUILD / "spawn").read_bytes())
        linked = self.root.parent / "ad-hoc-spawn"
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-adhoc_codesign", "-e", "_main", "-o", linked, BUILD / "spawn.o"],
                       check=True, capture_output=True, timeout=15)
        raw = linked.read_bytes()
        cases = (
            (2, "zero", True, 0, True, b""),
            (2, "trap", True, 0, True, b"unexpected ARM64 exception 7"),
            (2, "abort", True, 0, True, b"guest abort (namespace 1, code 42) spawn probe"),
            (1, "nonzero", True, 0, True, b""),
            (1, "trap", True, 125, True, b"required child 2 terminated by guest signal 5"),
            (1, "signal-term", True, 0, True, b"guest abort (namespace 2, code 15)"),
            (3, "error", True, 0, True, b"expected Darwin svc #0x80"),
            (3, "abort", True, 125, True, b"required child 2 terminated by guest signal 6"),
            (3, "nonzero", True, 125, True, b"required child 2 exited with status 37"),
            (3, "trap", False, 0, False, b"unsupported-spawn-policy=crash-entitlement"),
            (4, "zero", True, 0, False, b"unsupported-spawn-policy=crash-policy"),
        )
        for policy, mode, entitled, status, spawned, marker in cases:
            with self.subTest(policy=policy, mode=mode, entitled=entitled):
                init, trust = critical_spawn_fixture(raw, entitled)
                image.write_bytes(init)
                (self.root / "StaticTrustCache").write_bytes(trust)
                p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--network", "off",
                                    "--trace", "--timeout-ms", "6000", "--guest-env", f"SPAWN_CRITICAL={mode}",
                                    "--guest-env", f"SPAWN_POLICY={policy}"],
                                   capture_output=True, timeout=10)
                self.assertEqual(p.returncode, status, p.stderr)
                self.assertEqual(b"host-pid=" in p.stderr, spawned, p.stderr)
                self.assertIn(marker, p.stderr)
                self.assertEqual(p.stdout, b"reaped child\n" if spawned and status == 0 else b"")

    def test_boot_spawn_coalitions(self):
        folder = self.root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "spawn-child"):
            (folder / name).write_bytes(probe)
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--guest-env", "SPAWN_COALITIONS=1",
                            "--timeout-ms", "10000"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stderr), (0, b""), p.stderr)
        resource, jetsam, child_resource, child_jetsam = struct.unpack("<4Q", p.stdout)
        self.assertEqual((child_resource, child_jetsam), (resource, jetsam))

    def test_boot_registered_memory(self):
        folder = self.root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "spawn-child"):
            (folder / name).write_bytes(probe)
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--guest-env", "SPAWN_MEMORY=1",
                            "--timeout-ms", "10000"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))

    def test_boot_nested_spawn(self):
        folder = self.root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "spawn-child"):
            (folder / name).write_bytes(probe)
        data = self.root.parent / "data"
        data.mkdir()
        marker = data / "spawn-tree"
        for limit in (None, 2, 3, 12):
            with self.subTest(limit=limit):
                if marker.exists():
                    marker.unlink()
                option = "--process-limit" if limit == 12 else "--boot-process-limit"
                budget = [] if limit is None else [option, str(limit)]
                p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--system-data", data,
                                    *budget, "--guest-env", f"SPAWN_TREE={limit or 1}", "--timeout-ms", "10000"],
                                   capture_output=True, timeout=15)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"", b""))
                if limit == 2:
                    self.assertFalse(marker.exists())
                else:
                    self.assertEqual(marker.read_bytes(), struct.pack("<II", 3, 2))

    def test_boot_child_execve(self):
        folder = self.root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "spawn-child", "replacement"):
            (folder / name).write_bytes(probe)
        for options in ([], ["--guest-env", "EXEC_IMPL=spawn"]):
            with self.subTest(options=options):
                data = self.root.parent / ("setexec-data" if options else "exec-data")
                data.mkdir()
                p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--system-data", data,
                                    "--guest-env", "EXEC_PROBE=parent", *options, "--timeout-ms", "10000"],
                                   capture_output=True, timeout=15)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"exec child\n", b""))

    def test_boot_observes_child_identity_after_exec(self):
        self.check_boot_child_signing("plain")

    def test_boot_observes_child_identity_der_after_exec(self):
        for mode in ("trusted", "tampered", "untrusted"):
            with self.subTest(mode=mode):
                self.check_boot_child_signing(mode)

    def check_boot_child_signing(self, mode):
        root = self.root / mode
        root.mkdir()
        for name, data in ((self.dyld.relative_to(self.root), self.dyld.read_bytes()),
                           (self.cache.relative_to(self.root), self.cache.read_bytes())):
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        folder = root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "identity-unsigned"):
            (folder / name).write_bytes(probe)
        for name in ("identity-before", "identity-after"):
            subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                            "-adhoc_codesign", "-e", "_main", "-o", name, BUILD / "spawn.o"],
                           cwd=folder, check=True, capture_output=True, timeout=15)
        if mode != "plain":
            launchd = folder / "launchd"
            launchd.write_bytes((folder / "identity-before").read_bytes())
            init_hash = sha256(fixture_code_directory(launchd.read_bytes())[2]).digest()[:20]
            entries = [(init_hash, 0)]
            for stage, name in enumerate(("identity-before", "identity-after")):
                path = folder / name
                value = b"\xff" if stage == 0 else b"\0"
                payload = bytes.fromhex("70 0d 02 01 01 b0 08 30 06 0c 01 61 01 01") + value
                signed, digest = signed_fixture_slot(path.read_bytes(), 7, 0xfade7172, payload)
                if stage == 1 and mode == "tampered":
                    signed = signed[:-1] + b"\xff"
                path.write_bytes(signed)
                if mode != "untrusted":
                    entries.append((digest, 0))
            (root / "StaticTrustCache").write_bytes(fixture_trust(*entries))
        data = self.root.parent / ("data-" + mode)
        data.mkdir()
        p = subprocess.run([HOST, "--boot", "--sysroot", root, "--system-data", data,
                            "--guest-env", "EXEC_IDENTITY=1", "--guest-env", f"DER_MODE={mode}",
                            "--trace", "--timeout-ms", "10000"],
                           capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout), (0, b""), p.stderr[-8000:])

    def test_boot_rejects_unrecognized_exec_constraint_profile(self):
        folder = self.root / "sbin"
        folder.mkdir()
        probe = (BUILD / "spawn").read_bytes()
        for name in ("launchd", "spawn-child"):
            (folder / name).write_bytes(probe)
        linked = self.root.parent / "ad-hoc-replacement"
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-adhoc_codesign", "-e", "_main", "-o", linked, BUILD / "spawn.o"],
                       check=True, capture_output=True, timeout=15)
        replacement, trust = critical_spawn_fixture(linked.read_bytes(), False, category=2)
        (folder / "replacement").write_bytes(replacement)
        (self.root / "StaticTrustCache").write_bytes(trust)
        data = self.root.parent / "exec-reject-data"
        data.mkdir()
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--system-data", data,
                            "--guest-env", "EXEC_PROBE=parent",
                            "--trace", "--timeout-ms", "10000"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout), (38, b""), p.stderr)
        self.assertRegex(p.stderr, rb"execve\[59\].* path=/sbin/replacement -> errno 2d")

    def test_boot_inherits_bootstrap_send_right(self):
        self.check_boot_ipc(b"boot IPC OK\n")

    def test_boot_inherits_registered_send_right(self):
        self.check_boot_ipc(b"registered IPC OK\n", "--guest-env", "BOOT_REGISTERED=1")

    def test_boot_preserves_bootstrap_across_exec(self):
        self.check_boot_ipc(b"boot IPC OK\n", "--guest-env", "BOOT_BOOTSTRAP_EXEC=1", replace=True)

    def check_boot_ipc(self, expected, *options, replace=False):
        if not HOST.resolve().with_name("iuwp_phase3.dll").is_file():
            self.skipTest("build the matching x64 WSM IPC bridge to test cross-process bootstrap")
        image = self.root / "sbin/launchd"
        image.parent.mkdir()
        probe = (BUILD / "bootipc").read_bytes()
        image.write_bytes(probe)
        (image.parent / "boot-ipc-child").write_bytes(probe)
        with subprocess.Popen([HOST, "--boot", "--sysroot", self.root, "--trace", "--timeout-ms", "10000", *options],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                out, trace = proc.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()
                raise
        self.assertEqual((proc.returncode, out), (0, expected), trace[-2800:])
        launched = re.findall(rb" pid=(\d+) host-pid=(\d+) suspended=0", trace)
        self.assertEqual([int(pid) for pid, _ in launched], [2, 3])
        self.assertEqual(len({proc.pid, *(int(host) for _, host in launched)}), 3)
        parents = re.findall(rb"ipc=boot-copy port=[a-f0-9]+ task=(\d+)", trace)
        children = re.findall(rb"ipc=boot-adopt port=[a-f0-9]+ task=(\d+)", trace)
        self.assertEqual(len(parents), 2)
        if replace:
            self.assertEqual(len(children), 4)
            self.assertEqual(children[::2], children[1::2])
            children = children[::2]
        self.assertEqual(len(children), 2)
        self.assertEqual(parents[0], parents[1])
        self.assertEqual(len({parents[0], *children}), 3)
        for task in set(parents + children):
            self.assertIn(b"sender=" + task + b" ", trace)

    def test_boot_drops_spawn_credentials(self):
        if not HOST.resolve().with_name("iuwp_phase3.dll").is_file():
            self.skipTest("build the matching x64 WSM IPC bridge to test boot audit credentials")
        self.check_boot_spawn_policy("BOOT_CREDENTIALS", b"registered IPC OK\n", b"credential-image")

    def test_boot_sets_foreground_policy(self):
        self.check_boot_spawn_policy("BOOT_FOREGROUND", b"foreground policy OK\n", b"app-default-image")

    def test_boot_applies_port_hard_limit(self):
        self.check_boot_spawn_policy("BOOT_PORT_LIMIT", b"port hard limit OK\n", b"port-limit-image")

    def check_boot_spawn_policy(self, key, expected, image_failure):
        folder = self.root / "sbin"
        folder.mkdir()
        object_file = BUILD / "bootipc.o"
        init_plain = self.root.parent / "fixture-init"
        child_path = folder / "boot-ipc-child"
        for path in (init_plain, child_path):
            subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                            "-adhoc_codesign", "-e", "_main", "-o", path, object_file],
                           check=True, capture_output=True, timeout=15)
        signed_init, init_hash = fixture_init_parent(init_plain.read_bytes())
        child_hash = sha256(fixture_code_directory(child_path.read_bytes())[2]).digest()[:20]
        launchd = folder / "launchd"
        trust = self.root / "StaticTrustCache"
        for mode in ("unverified", "untrusted-child", "accepted"):
            with self.subTest(mode=mode):
                launchd.write_bytes(init_plain.read_bytes() if mode == "unverified" else signed_init)
                entries = [(init_hash, 0)]
                if mode != "untrusted-child":
                    entries.append((child_hash, 0))
                trust.write_bytes(fixture_trust(*entries))
                p = subprocess.run([HOST, "--boot", "--sysroot", self.root, "--trace", "--timeout-ms", "10000",
                                    "--guest-env", f"{key}={mode}"],
                                   capture_output=True, timeout=15)
                self.assertEqual(p.returncode, 0, p.stderr)
                if mode == "accepted":
                    self.assertEqual(p.stdout, expected)
                    self.assertIn(b"system-init=verified kernel-parent", p.stderr)
                    if key == "BOOT_CREDENTIALS":
                        self.assertIn(b"audit-pid=2 audit-uid=501 audit-gid=20", p.stderr)
                        self.assertIn(b"audit-pid=3 audit-uid=501 audit-gid=20", p.stderr)
                    if key == "BOOT_PORT_LIMIT":
                        self.assertRegex(p.stderr, rb"_kernelrpc_mach_port_allocate_trap[^\r\n]+ -> 0\r?\n"
                                         rb"(?:x\d+=[^\r\n]+\r?\n|stop [^\r\n]+\r?\n)*"
                                         rb"system child: guest IPC port hard limit 6 exceeded by PID 2 \(8 entries\)")
                else:
                    self.assertNotIn(b" host-pid=", p.stderr)
                    if mode == "untrusted-child":
                        self.assertIn(b"unsupported-spawn-policy=" + image_failure, p.stderr)

    def test_boot_rejects_invalid_static_trust_cache(self):
        self.install_init()
        (self.root / "StaticTrustCache").write_bytes(b"invalid cache")
        p = subprocess.run([HOST, "--boot", "--sysroot", self.root], capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout), (125, b""), p.stderr)
        self.assertIn(b"invalid static trust cache", p.stderr)

    def test_boot_requires_system_image(self):
        command = [HOST, "--boot", "--sysroot", self.root]
        p = subprocess.run(command, capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"/sbin/launchd", p.stderr)

    def test_boot_rejects_app_and_loader_overrides(self):
        image = self.install_init()
        root = ["--sysroot", self.root]
        for args in ([], [*root, image], [*root, "--home", self.root.parent],
                     [*root, "--dyld", self.dyld], [*root, "--cache", self.cache],
                     [*root, "--bundle-id", "org.iuwp.test"], [*root, "--uikit-runtime", self.root]):
            with self.subTest(args=args):
                p = subprocess.run([HOST, "--boot", *args], capture_output=True, timeout=10)
                self.assertEqual((p.returncode, p.stdout), (125, b""), p.stderr)
                self.assertIn(b"--boot", p.stderr)

    def test_readonly_system(self):
        p = self.run_image()
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dyld_v1", b""))
        self.assertEqual(self.dyld.read_bytes(), (BUILD / "linker-probe").read_bytes())

    def test_standalone_image_directory(self):
        image = self.root.parent / "独立程序"
        image.write_bytes((BUILD / "sysroot").read_bytes())
        sibling = image.with_name("private.txt")
        sibling.write_bytes(b"outside the guest bundle")
        p = self.run_image(image, sibling.name)
        self.assertEqual((p.returncode, p.stderr), (0, b""))
        self.assertEqual(p.stdout, b".\0..\0" + image.name.encode() + b"\0")

    def test_sysctl_with_pac(self):
        p = self.run_image("sysctl")
        self.assertEqual((p.returncode, p.stderr), (0, b""))

    def test_installed_app(self):
        ipa = self.root.parent / "system.ipa"
        package(ipa, "org.iuwp.system", image=(BUILD / "sysroot").read_bytes())
        cmd = [sys.executable, BUILD.parent / "tools/ipa.py", "--library", self.root.parent / "apps"]
        subprocess.run([*cmd, "install", ipa], capture_output=True, check=True)
        p = subprocess.run([*cmd, "run", "--sysroot", self.root, "org.iuwp.system"],
                           capture_output=True, timeout=10)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dyld_v1", b""))

    def test_installed_app_helper_uses_application_volume_types(self):
        ipa = self.root.parent / "helper.ipa"
        identifier = "org.iuwp.volume"
        probe = (BUILD / "spawn").read_bytes()
        package(ipa, identifier, image=probe)
        with zipfile.ZipFile(ipa, "a") as archive:
            archive.writestr("Payload/Counter.app/Helpers/app-child", probe)
        cmd = [sys.executable, BUILD.parent / "tools/ipa.py", "--library", self.root.parent / "apps"]
        subprocess.run([*cmd, "install", ipa], capture_output=True, check=True)
        p = subprocess.run([*cmd, "run", "--host", HOST, "--sysroot", self.root, "--network", "off", "--trace",
                            identifier, "--app-parent", "/outside"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout), (0, b""), p.stderr)
        self.assertRegex(p.stderr, rb"statfs64\[345\].* path=/ -> 0")

    def test_missing_files(self):
        self.cache.unlink()
        self.assertIn(b"no ARM64 dyld shared cache", self.run_image().stderr)
        self.dyld.unlink()
        self.assertIn(b"missing system interpreter", self.run_image().stderr)

    def test_interpreter_escape(self):
        exe = self.root.parent / "bad"
        image = (BUILD / "sysroot").read_bytes()
        exe.write_bytes(image.replace(b"/usr/lib/dyld", b"/../file/dyld"))
        self.assertIn(b"invalid interpreter path", self.run_image(exe).stderr)


class CachedLibrary(unittest.TestCase):
    name = b"/usr/lib/libcached.dylib"
    address = BASE + 2 * PAGE

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.path = self.folder / "dyld_shared_cache_arm64"
        source = (BUILD / "libcached.dylib").read_bytes()
        self.main = header(2, [(BASE, 1, 0, 0, 1), (BASE + 5 * PAGE, 1, 1, 0, 1)], bytes(16))
        subcache(self.main, PAGE, b".01.text")
        self.sub = header(4, [(BASE + PAGE, 1, 0, 0, 1), (self.address, 2, 1, 0, 5),
                              (self.address + 2 * PAGE, 1, 3, 0, 3)], SUB_ID)
        self.index(0, self.name, self.address)
        # Preserve the compiled ARM64 instructions and relative init offsets.
        # Move __LINKEDIT into the main file, leave the zero-fill data page writable.
        self.sub[PAGE:3 * PAGE] = source[:2 * PAGE]
        self.main[PAGE:len(source) - PAGE] = source[2 * PAGE:]
        pos = PAGE + 32
        for _ in range(struct.unpack_from("<I", source, 16)[0]):
            cmd, size = struct.unpack_from("<II", self.sub, pos)
            if cmd == 0x19:
                va = struct.unpack_from("<Q", self.sub, pos + 24)[0]
                struct.pack_into("<Q", self.sub, pos + 24, va + self.address)
                for section in range(pos + 72, pos + size, 80):
                    addr = struct.unpack_from("<Q", self.sub, section + 32)[0]
                    struct.pack_into("<Q", self.sub, section + 32, addr + self.address)
                    if self.sub[section:section + 7] == b"__text\0":
                        self.code_address = addr
                        self.code_offset = struct.unpack_from("<I", self.sub, section + 48)[0]
                if self.sub[pos + 8:pos + 18] == b"__LINKEDIT":
                    self.assertEqual(va, PAGE * 3)
                    struct.pack_into("<Q", self.sub, pos + 40, PAGE)
            elif cmd == 0x80000033:
                self.export = pos + 8
                offset = struct.unpack_from("<I", self.sub, self.export)[0]
                struct.pack_into("<I", self.sub, self.export, offset - PAGE)
            pos += size

    def index(self, index, name, address):
        struct.pack_into("<II", self.main, 0x1c0, 0x800, index + 1)
        pos = 0x900 + index * 128
        struct.pack_into("<3QII", self.main, 0x800 + index * 32, address, 0, 0, pos, 0)
        struct.pack_into("128s", self.main, pos, name)

    def save(self):
        self.path.write_bytes(self.main)
        Path(str(self.path) + ".01.text").write_bytes(self.sub)

    def launch(self, code=20):
        self.save()
        p = subprocess.run([HOST, "--cache", self.path, BUILD / "cache-start"],
                           capture_output=True, timeout=10)
        self.assertEqual(p.returncode, code, p.stderr)
        return p.stderr

    def test_compiled_initializers(self):
        self.assertEqual(self.launch(), b"")
        self.assertEqual(self.launch(), b"")

    def test_exception_identifies_cached_image(self):
        # An actual BRK in the compiled library still terminates the guest.
        struct.pack_into("<I", self.sub, PAGE + self.code_offset, 0xd4200020)
        diagnostic = self.launch(125)
        self.assertIn(b"unexpected ARM64 exception", diagnostic)
        self.assertIn(f"in libcached.dylib+{self.code_address:#x}".encode(), diagnostic)

    def test_ipa(self):
        self.save()
        ipa = self.folder / "cached.ipa"
        package(ipa, "org.iuwp.cached", image=(BUILD / "cache-start").read_bytes())
        cli = [sys.executable, BUILD.parent / "tools/ipa.py", "--library", self.folder / "apps"]
        subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
        p = subprocess.run([*cli, "run", "--cache", self.path, "org.iuwp.cached"],
                           capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 20, p.stderr)

    def test_alias(self):
        self.index(0, b"/usr/lib/renamed.dylib", self.address)
        trie = bytes([0, 1]) + self.name + bytes([0, len(self.name) + 4, 1, 0, 0])
        struct.pack_into("<QQ", self.main, 0x108, BASE + PAGE + 0x800, len(trie))
        self.sub[0x800:0x800 + len(trie)] = trie
        self.assertEqual(self.launch(), b"")
        self.sub[0x800 + len(trie) - 2] = 9
        self.assertIn(b"path alias", self.launch(125))

    def umbrella(self, target):
        self.index(0, self.name, BASE + PAGE + 0x1000)
        self.index(1, b"/usr/lib/child.dylib", self.address)
        self.index(2, b"/usr/lib/alias.dylib", self.address)
        commands = struct.pack("<II16s4Q4I", 0x19, 72, b"__TEXT", BASE + PAGE + 0x1000,
                               0x1000, 0x1000, 0x1000, 1, 1, 0, 0)
        for path in (target, b"/usr/lib/alias.dylib"):
            commands += struct.pack("<6I40s", 0x8000001f, 64, 24, 0, 0, 0, path)
        struct.pack_into("<8I", self.sub, 0x1000, 0xfeedfacf, 0x100000c, 0, 6, 3, len(commands), 0, 0)
        self.sub[0x1020:0x1020 + len(commands)] = commands

    def test_umbrella_and_single_initialization(self):
        self.umbrella(b"/usr/lib/child.dylib")
        self.assertEqual(self.launch(), b"")

    def test_cycle(self):
        self.umbrella(self.name)
        self.assertIn(b"re-exports", self.launch(125))

    def test_missing_library(self):
        self.index(0, b"/usr/lib/renamed.dylib", self.address)
        self.assertIn(b"unavailable cached library", self.launch(125))

    def test_invalid_linkedit(self):
        struct.pack_into("<I", self.sub, self.export, 0xffffffff)
        self.assertIn(b"outside __LINKEDIT", self.launch(125))


if __name__ == "__main__":
    unittest.main(verbosity=2)
