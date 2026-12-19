# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
# Adapted from ioswine 6abc931e tests/apps/NetProbe/{public_chain.py,trust-bridge/run.py}.
"""Replay a public peer chain against the firmware's trustd. Only --fetch contacts the site."""
import argparse
from contextlib import ExitStack
from datetime import datetime, timezone
import http.client
import json
import os
from pathlib import Path
import plistlib
import re
import ssl
import subprocess
import sys
import tempfile
import time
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


def shared_worker(folder, sysroot, host, chain):
    """Launch two private WSM tasks whose trusted caller identity comes from process creation."""
    import _winapi
    import msvcrt

    program = build_guest(folder)
    blob, count = fixture(chain, False)
    expected = {
        "valid": f"public trust mode=valid certs={count} accepted=1 domain=(none) code=0",
        "wrong": f"public trust mode=wrong certs={count} accepted=0 domain=NSOSStatusErrorDomain code=-67602",
    }
    handles = set()

    def pipe():
        pair = _winapi.CreatePipe(None, 0)
        handles.update(pair)
        return pair

    def close(handle):
        if handle in handles:
            handles.remove(handle)
            _winapi.CloseHandle(handle)

    def launch(label, arguments, inherited):
        startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": list(inherited)})
        for handle in inherited:
            os.set_handle_inheritable(handle, True)
        try:
            log = folder / (label + ".log")
            output = folder / (label + ".out")
            proc = subprocess.Popen([host, *map(str, arguments)], stdout=stack.enter_context(output.open("wb")),
                                    stderr=stack.enter_context(log.open("wb")), startupinfo=startup,
                                    close_fds=True)
        finally:
            for handle in inherited:
                close(handle)

        def reap():
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)
        stack.callback(reap)
        return proc, output, log

    def close_all():
        for handle in tuple(handles):
            close(handle)

    with ExitStack() as stack:
        stack.callback(close_all)
        worker_handles, worker_arguments, apps = [], [], {}
        for mode in expected:
            home = folder / mode
            (home / "Documents").mkdir(parents=True)
            (home / "Documents/public-chain.plist").write_bytes(blob)
            worker_input, app_output = pipe()
            app_input, worker_output = pipe()
            app, result, log = launch(mode, [
                "--trust-shared-client", app_input, app_output,
                "--sysroot", sysroot, "--home", home, "--network",
                "loopback" if mode == "wrong" else "off", "--trace",
                "--timeout-ms", 55000, program, "scoped", mode, "hold",
            ], (app_input, app_output))
            # The worker derives the audit PID from a pinned, query-only
            # process handle, paired with that launch's private transport.
            process = _winapi.OpenProcess(0x1000, False, app.pid)
            handles.add(process)
            worker_handles.extend((worker_input, worker_output, process))
            worker_arguments.extend((worker_input, worker_output, process))
            apps[mode] = (app, result, log)

        control_input, control_output = pipe()
        report_input, report_output = pipe()
        command_fd = msvcrt.open_osfhandle(control_output, os.O_WRONLY | os.O_BINARY)
        handles.remove(control_output)
        command = stack.enter_context(os.fdopen(command_fd, "wb", 0))
        report_fd = msvcrt.open_osfhandle(report_input, os.O_RDONLY | os.O_BINARY)
        handles.remove(report_input)
        report = stack.enter_context(os.fdopen(report_fd, "rb", 0))
        worker, _, worker_log = launch("worker", [
            "--trust-shared-worker", *worker_arguments, control_input, report_output, sysroot, 1,
        ], [*worker_handles, control_input, report_output])
        unauthorized = subprocess.run([host, "--trust-shared-client", "0", "0", program],
                                      capture_output=True, timeout=10)
        assert unauthorized.returncode == 125 and b"invalid inherited trust pipe" in unauthorized.stderr
        deadline = time.monotonic() + 36
        while True:
            accepted = []
            for mode, (app, result, log) in apps.items():
                assert app.poll() is None, (mode, result.read_bytes(), log.read_bytes()[-2400:])
                marker = folder / mode / "ready"
                accepted.append(marker.is_file() and marker.read_bytes() == (b"0" if mode == "valid" else b"1"))
            if all(accepted):
                break
            assert worker.poll() is None and time.monotonic() < deadline, worker_log.read_bytes()[-2800:]
            time.sleep(.1)

        valid, valid_result, valid_log = apps["valid"]
        wrong, wrong_result, wrong_log = apps["wrong"]
        command.write(b"\x00")
        assert report.read(1) == b"\x00", worker_log.read_bytes()[-2800:]
        assert valid.poll() is None and worker.poll() is None and wrong.poll() is None
        (folder / "valid/continue").touch()
        assert valid.wait(timeout=20) == 25, valid_log.read_bytes()[-2800:]
        valid_lines = valid_result.read_text().splitlines()
        denied = f"public trust mode=valid certs={count} accepted=0 domain=NSOSStatusErrorDomain code=-4"
        assert valid_lines == [expected["valid"], denied], valid_lines
        assert worker.poll() is None and wrong.poll() is None
        (folder / "wrong/continue").touch()
        assert wrong.wait(timeout=30) == 25, wrong_log.read_bytes()[-2800:]
        wrong_lines = wrong_result.read_text().splitlines()
        assert wrong_lines == [expected["wrong"], expected["wrong"],
                               expected["wrong"].replace("code=-67602", "code=-4")], wrong_lines
        assert worker.wait(timeout=10) == 0, worker_log.read_bytes()[-2800:]

        trace = worker_log.read_bytes()
        callers = re.findall(rb"trustd audit-caller=(\d+)", trace)
        assert sorted(map(int, callers)) == sorted([valid.pid] * 2 + [wrong.pid] * 3), callers
        requests = re.findall(rb"trustd mach=request task=(\d+) sender=(\d+)", trace)
        assert len(requests) == 3 and len({worker for worker, _ in requests}) == 1 and len({client for _, client in requests}) == 2
        assert trace.count(b"trustd reply id=20000000") == 3
        assert all(b" trust=" not in log.read_bytes() for _, _, log in apps.values())
        record = {
            "worker": worker.pid,
            "clients": {mode: apps[mode][0].pid for mode in expected},
            "requests": [{"workerTask": int(listener), "clientTask": int(client)} for listener, client in requests],
            "auditCallers": list(map(int, callers)),
            "unauthorizedExit": unauthorized.returncode,
            "revokedClientResults": valid_lines,
            "survivorResults": wrong_lines,
            "workerExit": worker.returncode,
        }
        (folder / "verification.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
        print(f"Original trustd Windows PID {worker.pid} served clients {valid.pid}/{wrong.pid}, WSM {requests}.")
        print("The unauthorized launch and keychain-enabled evaluation were denied.")
        print("The supervisor retired one live client; the other received its second original reply.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--fetch", action="store_true", help=f"capture https://{SITE}/todos/1 via Python 3.13+")
    parser.add_argument("--chain", type=Path, help="read public-chain.plist offline, or save a new one with --fetch")
    parser.add_argument("--shared", action="store_true", help="check one offline original worker and two independently scoped clients")
    parser.add_argument("--logs", type=Path, help="retain the shared worker and application logs in a new directory")
    options, rest = parser.parse_known_args()
    if not options.chain and not options.fetch:
        parser.error("specify --chain FILE for offline replay or --fetch for a live capture")
    if options.fetch and options.chain and options.chain.exists():
        parser.error("chain file already exists; omit --fetch to reuse it")
    if options.shared:
        if options.fetch or rest:
            parser.error("--shared requires an existing offline chain and takes no unittest selectors")
        with tempfile.TemporaryDirectory(prefix="int-shared-trustd-") as temporary:
            target = options.logs or Path(temporary)
            if options.logs:
                target.mkdir()
            shared_worker(target.resolve(), options.sysroot.resolve(), options.host.resolve(), options.chain.resolve())
    else:
        unittest.main(argv=[sys.argv[0], *rest])
