# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
# Adapted from ioswine 6abc931e tests/apps/NetProbe/{public_chain.py,trust-bridge/run.py}.
"""Replay a public peer chain against the firmware's trustd. Only --fetch contacts the site."""
import argparse
from datetime import datetime, timezone
import http.client
import json
from pathlib import Path
import plistlib
import re
import ssl
import subprocess
import sys
import tempfile
import unittest

from ld64 import ROOT, linker
from taplamp import ZIG

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

SITE = "jsonplaceholder.typicode.com"


def capture():
    # get_unverified_chain returns exactly the peer's list, not a replacement
    # for verification. connect() first checks both the chain and the hostname.
    conn = http.client.HTTPSConnection(SITE, timeout=12, context=ssl.create_default_context())
    try:
        conn.connect()
        tls = conn.sock
        peer = tls.get_unverified_chain()
        verified = tls.get_verified_chain()
        if not peer or len(verified) < 2 or peer[0] != verified[0]:
            raise ValueError("missing verified server certificate")
        if peer[-1] == verified[-1]:
            peer.pop()
        if verified[-1] in peer:
            raise ValueError("unexpected trust anchor among the intermediates")
        now = datetime.now(timezone.utc).replace(microsecond=0)
        after = ssl.cert_time_to_seconds(tls.getpeercert()["notAfter"])
        expired = datetime.fromtimestamp(after + 1, timezone.utc)
        conn.request("GET", "/todos/1", headers={"Connection": "close"})
        response = conn.getresponse()
        if response.status != 200 or json.loads(response.read(8192)).get("id") != 1:
            raise ValueError(f"unexpected fixture response (HTTP {response.status})")
        return {"peer": peer, "date": now, "expired": expired}
    finally:
        conn.close()


def fixture(path, fetch):
    if fetch:
        data = capture()
    else:
        if path.stat().st_size > 1024 * 1024:
            raise ValueError("public-chain.plist exceeds 1 MiB")
        data = plistlib.loads(path.read_bytes(), aware_datetime=True)
    peer, date, expired = data["peer"], data["date"], data["expired"]
    if not (isinstance(peer, list) and 2 <= len(peer) <= 8 and
            all(isinstance(cert, bytes) and 0 < len(cert) <= 65536 for cert in peer) and
            isinstance(date, datetime) and isinstance(expired, datetime) and date < expired):
        raise ValueError("expected 2–8 peer certificates, capture time and leaf expiry control")
    blob = plistlib.dumps({"peer": peer, "date": date, "expired": expired},
                          fmt=plistlib.FMT_BINARY, aware_datetime=True)
    if fetch and path:
        with path.open("xb") as output:
            output.write(blob)
    return blob, len(peer)


def build_guest(folder):
    source = ROOT / "tests/system"
    ioswine = ROOT / "third_party/ioswine"
    obj, exe = folder / "public_trust.o", folder / "public_trust"
    subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-O2", "-ffreestanding",
                    "-isystem", ZIG.parent / "lib/include", "-mno-red-zone", "-fno-stack-protector",
                    "-c", source / "public_trust.m",
                    "-o", obj], check=True)
    subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-e", "_main", "-o", exe, obj, source / "public_trust.tbd",
                    source / "objc.tbd", source / "stream.tbd", ioswine / "EditProbe/Foundation.tbd",
                    source / "pthread.tbd", ioswine / "TapLamp/libSystem.tbd"], check=True)
    return exe


class PublicTrust(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(prefix="iuwp-public-trust-")
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        if not (options.sysroot / "usr/libexec/trustd").is_file():
            raise RuntimeError("offline replay needs a sysroot containing usr/libexec/trustd")
        cls.exe = build_guest(cls.folder)
        cls.blob, cls.count = fixture(options.chain, options.fetch)

    def run_guest(self, mode):
        # Each case starts a fresh application and daemon with networking
        # disabled. Only the concurrent pair shares a process and cache.
        home = Path(tempfile.mkdtemp(prefix=mode + "-", dir=self.folder))
        (home / "Documents").mkdir()
        (home / "Documents/public-chain.plist").write_bytes(self.blob)
        command = [options.host, "--sysroot", options.sysroot, "--home", home, "--network", "off",
                   "--timeout-ms", "45000", "--trace", self.exe, mode]
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as app:
            try:
                out, err = app.communicate(timeout=55)
            except subprocess.TimeoutExpired:
                app.kill()
                raise
            starts = re.findall(rb" trustd client=(\d+) worker=(\d+)", err)
            self.assertEqual(len(starts), 1, err[-1200:])
            client, worker = map(int, starts[0])
            self.assertEqual(client, app.pid)
            self.assertNotEqual(client, worker)
            callers = re.findall(rb" trustd audit-caller=(\d+) ", err)
            self.assertEqual(callers, [str(client).encode()] * (3 if mode == "parallel" else 2), err[-1200:])
            routes = re.findall(rb" trustd mach=(request|reply) task=(\d+) sender=(\d+) receive=([0-9a-f]+) bytes=(\d+)", err)
            if options.host.resolve().with_name("iuwp_phase3.dll").is_file():
                self.assertEqual(len(routes), 4 if mode == "parallel" else 2, err[-1200:])
                for request, reply in zip(routes[::2], routes[1::2]):
                    self.assertEqual((request[0], reply[0]), (b"request", b"reply"))
                    self.assertNotEqual(request[1], request[2])
                    self.assertEqual(request[1:3], reply[2:0:-1])
                    self.assertEqual(request[1:4], routes[0][1:4])
                    self.assertEqual(reply[1:4], routes[1][1:4])
                    self.assertTrue(all(int(r[3], 16) and 0 < int(r[4]) <= 65512 for r in (request, reply)))
            else:
                self.assertFalse(routes)
            self.assertNotIn(b" trust=", err)
            return subprocess.CompletedProcess(command, app.returncode, out, err)

    def expected(self, mode, code):
        count = 1 if mode == "incomplete" else self.count
        domain = "NSOSStatusErrorDomain" if code else "(none)"
        return (f"public trust mode={mode} certs={count} accepted={int(not code)} "
                f"domain={domain} code={code}\n").encode()

    def check(self, mode, code):
        p = self.run_guest(mode)
        count = 1 if mode == "incomplete" else self.count
        details = p.stderr[-1500:].decode(errors="replace")
        self.assertEqual((p.returncode, p.stdout), (25 if code else 0, self.expected(mode, code)), details)
        self.assertIn(f" trustd op8 decode=6 certs={count}\n".encode(), p.stderr, details)
        self.assertIn(b" trustd reply id=20000000 ", p.stderr, details)

    def test_valid(self):
        self.check("valid", 0)

    def test_wrong_name(self):
        self.check("wrong", -67602)

    def test_expired(self):
        self.check("expired", -67818)

    def test_missing_intermediate(self):
        self.check("incomplete", -25318)

    def test_parallel(self):
        p = self.run_guest("parallel")
        details = p.stderr[-1500:].decode(errors="replace")
        self.assertEqual(p.returncode, 0, details)
        self.assertCountEqual(p.stdout.splitlines(keepends=True),
                              [self.expected("valid", 0), self.expected("wrong", -67602)])
        self.assertEqual(p.stderr.count(b" trustd listener="), 1, details)
        self.assertEqual(p.stderr.count(f" trustd op8 decode=6 certs={self.count}".encode()), 2, details)
        self.assertEqual(p.stderr.count(b" trustd reply id=20000000 "), 2, details)
        events = re.findall(rb"trustd (submitted|delivered) ticket=(\d+) port=([0-9a-f]+)", p.stderr)
        self.assertEqual(len(events), 4, details)
        first, second = events[0][2], events[1][2]
        self.assertNotEqual(first, second, details)
        self.assertEqual(events, [(b"submitted", b"1", first), (b"submitted", b"2", second),
                                  (b"delivered", b"1", first), (b"delivered", b"2", second)], details)
        self.assertNotIn(b" trust=", p.stderr, "unexpected host verifier fallback")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--fetch", action="store_true", help=f"capture https://{SITE}/todos/1 via Python 3.13+")
    parser.add_argument("--chain", type=Path, help="read public-chain.plist offline, or save a new one with --fetch")
    options, rest = parser.parse_known_args()
    if not options.chain and not options.fetch:
        parser.error("specify --chain FILE for offline replay or --fetch for a live capture")
    if options.fetch and options.chain and options.chain.exists():
        parser.error("chain file already exists; omit --fetch to reuse it")
    unittest.main(argv=[sys.argv[0], *rest])
