"""Build and run ioswine's unchanged SQLite probe against the local iOS cache."""
import argparse
from contextlib import closing
import hashlib
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest

from ipa import BUILD, HOST, ROOT
from ld64 import linker


def build():
    source = ROOT / "third_party/ioswine"
    inputs = {
        "SQLite/sqlite_test.c": "6137d9c36b9d91bd3c7221dd74f8137aade2b9749adb4824ed287271d222257e",
        "SQLite/libsqlite3.tbd": "9d7fa2b55e83a80fc38a99793dd9cbd80d257d7e37591612ebb8f25f0014e769",
        "TapLamp/libSystem.tbd": "7e453e22668953703ec656e4c34a0a0073ea5bf3c5d398670c3a4402f91fb964",
    }
    for relative, digest in inputs.items():
        if hashlib.sha256((source / relative).read_bytes()).hexdigest() != digest:
            raise ValueError(f"{relative} differs from the upstream fixture")
    zig = ROOT / ".venv/Lib/site-packages/ziglang"
    BUILD.mkdir(exist_ok=True)
    obj, exe = BUILD / "sqlite_test.o", BUILD / "sqlite_test"
    subprocess.run([zig / "zig.exe", "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding",
                    "-isystem", zig / "lib/include", "-nostdlib", "-fno-stack-protector", "-fblocks",
                    "-O2", "-c", source / "SQLite/sqlite_test.c", "-o", obj], check=True)
    subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-o", exe, "-e", "_main", obj,
                    source / "SQLite/libsqlite3.tbd", source / "TapLamp/libSystem.tbd"], check=True)
    return exe


class SQLite(unittest.TestCase):
    def test_wal(self):
        exe = build()
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp).resolve()
            relative = Path("Library/Application Support/sqltest.db")
            database = home / relative
            database.parent.mkdir(parents=True)
            (home / "tmp").mkdir()
            trace = ["--trace"] if args.trace else []
            p = subprocess.run([args.host, *trace, "--sysroot", args.sysroot, "--home", home,
                                exe, "/Data/" + relative.as_posix()], capture_output=True, timeout=30)
            if args.trace:
                sys.stderr.buffer.write(p.stderr)
            else:
                self.assertEqual(p.stderr, b"")
            self.assertEqual((p.returncode, p.stdout), (0, b"sqlite_test: OK\n"))
            # A second implementation reopens the same committed database.
            with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
                self.assertEqual(db.execute("PRAGMA journal_mode").fetchone(), ("wal",))
                self.assertEqual(db.execute("PRAGMA quick_check").fetchall(), [("ok",)])
                self.assertEqual(db.execute("SELECT id, msg FROM test_tab").fetchall(), [(1, "sqlite_test: OK")])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    parser.add_argument("--trace", action="store_true")
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
