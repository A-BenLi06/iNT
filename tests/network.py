"""Loopback only. Exercise Darwin TCP from actual ARM64 Mach-O binaries."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import re
import socket
import subprocess
import sys
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

HOST, SYSROOT = default_host(), None

HTTP = b"GET /iuwp HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n"
RESPONSE = b"HTTP/1.0 200 OK\r\nConnection: close\r\nContent-Length: 13\r\n\r\niUWP HTTP ok\n"


@contextmanager
def server(request, reply, ipv6=False):
    with socket.socket(socket.AF_INET6 if ipv6 else socket.AF_INET) as listener:
        listener.bind(("::1" if ipv6 else "127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(.1)
        stop = threading.Event()
        received = bytearray()
        errors = []

        def respond():
            try:
                while not stop.is_set():
                    try:
                        conn, _ = listener.accept()
                        break
                    except TimeoutError:
                        continue
                else:
                    return
                with conn:
                    conn.settimeout(8)
                    while len(received) < len(request):
                        data = conn.recv(4096)
                        if not data:
                            break
                        received.extend(data)
                    if reply is None:
                        stop.wait(8)
                    elif received == request:
                        if request == HTTP:
                            conn.sendall(reply[:-6])
                            time.sleep(.04)
                            conn.sendall(reply[-6:])
                        else:
                            conn.sendall(reply)
            except OSError as ex:
                errors.append(ex)

        thread = threading.Thread(target=respond)
        thread.start()
        try:
            yield str(listener.getsockname()[1])
        finally:
            stop.set()
            thread.join()
        if errors:
            raise errors[0]
        if received != request:
            raise AssertionError(f"unexpected client data {received!r}")


def json_server():
    request = b"GET /fixture.json HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n"
    body = b'{"fixture":"ioswine-loopback-v1"}'
    reply = (b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
             b"Content-Length: %d\r\n\r\n" % len(body)) + body
    return server(request, reply)


class Network(unittest.TestCase):
    def guest(self, name, *args, mode="loopback", system=False, timeout=15000, code=0):
        cmd = [HOST, "--trace", "--timeout-ms", str(timeout)]
        if mode is not None:
            cmd.extend(["--network", mode])
        if system:
            cmd.extend(["--sysroot", SYSROOT])
        p = subprocess.run([*cmd, BUILD / name, *args], capture_output=True, timeout=30)
        self.assertEqual(p.returncode, code, p.stderr[-2500:].decode(errors="replace"))
        return p

    def http(self, name, ipv6, mode, expected, system=False):
        with server(HTTP, RESPONSE, ipv6) as port:
            p = self.guest(name, port, *(["6"] if ipv6 else []), mode=mode, system=system)
            self.assertEqual(p.stdout, expected)

    def test_nonblocking_client(self):
        for ipv6 in (False, True):
            for mode in ("loopback", "client"):
                with self.subTest(ipv6=ipv6, mode=mode):
                    self.http("internet", ipv6, mode, b"internet ok\n")

    def test_local_wakeup_pair(self):
        p = self.guest("socketpair")
        self.assertEqual(p.stdout, b"socketpair ok\n")

    def test_preconnected_stream(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        with json_server() as port:
            p = self.guest("stream", port, system=True)
            self.assertEqual(p.stdout, b"stream ok\n")
            self.assertIn(b"socketpair[135]", p.stderr)
            self.assertIn(b"select[93]", p.stderr)

    def test_permissions(self):
        for mode in (None, "off"):
            self.guest("netcheck", "off", mode=mode)
        self.guest("netcheck", "policy")
        p = self.guest("netcheck", "policy", mode="unknown", code=125)
        self.assertIn(b"expected --network", p.stderr)

    def test_connection_refused(self):
        with socket.socket() as unused:
            unused.bind(("127.0.0.1", 0))
            self.guest("netcheck", "refused", str(unused.getsockname()[1]))

    def test_half_close_and_peek(self):
        with server(b"ping\n", b"pong\n") as port:
            self.guest("netcheck", "echo", port)

    def test_execution_deadline(self):
        with server(b"ping\n", None) as port:
            p = self.guest("netcheck", "stall", port, timeout=500, code=125)
            self.assertIn(b"execution budget", p.stderr)

    def test_libsystem(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        for ipv6 in (False, True):
            with self.subTest(ipv6=ipv6):
                self.http("network", ipv6, "loopback", b"http ok\n", True)

    def test_dispatch_during_read(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        with server(b"netwait\n", b"netwait\n") as port:
            p = self.guest("netwait", port, system=True)
            self.assertEqual(p.stdout, b"netwait ok\n")
            pattern = (rb"read(?:_nocancel)?\[\d+\] ([a-f0-9]+) [^\r\n]+ -> waiting thread=1"
                       rb".*?write(?:_nocancel)?\[\d+\] \1 [^\r\n]+ -> 8.*?resumed thread=1 -> [1-8]")
            self.assertTrue(re.search(pattern, p.stderr, re.S), p.stderr[-3000:])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--sysroot", type=Path)
    options, rest = parser.parse_known_args()
    HOST, SYSROOT = options.host, options.sysroot
    unittest.main(argv=[sys.argv[0], *rest])
