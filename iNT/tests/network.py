"""Local TCP fixtures and machine-name lookups from ARM64 Mach-O binaries."""
import argparse
from contextlib import contextmanager, ExitStack
import os
from pathlib import Path
import re
import select
import socket
import struct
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
def server(request, reply, ipv6=False, *, session=False, hostname=None):
    with ExitStack() as stack:
        listener = stack.enter_context(socket.socket(socket.AF_INET6 if ipv6 else socket.AF_INET))
        listener.bind(("::1" if ipv6 else "127.0.0.1", 0))
        listeners = [listener]
        if hostname:  # Let Apple's resolver and address selection choose the family.
            other = stack.enter_context(socket.socket(socket.AF_INET6))
            other.bind(("::1", listener.getsockname()[1]))
            listeners.append(other)
        for sock in listeners:
            sock.listen(1)
        stop = threading.Event()
        received = bytearray()
        errors = []

        def matches():
            if not session:
                return received == request
            host = hostname or ("[::1]" if ipv6 else "127.0.0.1")
            authority = f"host: {host}:{listener.getsockname()[1]}".encode()
            return (received.startswith(request) and received.endswith(b"\r\n\r\n") and
                    authority in received.lower().split(b"\r\n"))

        def respond():
            try:
                while not stop.is_set():
                    ready, _, _ = select.select(listeners, [], [], .1)
                    if ready:
                        conn, _ = ready[0].accept()
                        break
                else:
                    return
                with conn:
                    conn.settimeout(8)
                    while len(received) < (16384 if session else len(request)):
                        data = conn.recv(4096)
                        if not data:
                            break
                        received.extend(data)
                        if session and b"\r\n\r\n" in received:
                            break
                    if reply is None:
                        stop.wait(8)
                    elif matches():
                        if request == HTTP or session:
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
        if not matches():
            raise AssertionError(f"unexpected client data {received!r}")


def json_server(*, session=False, ipv6=False, named=False):
    request = b"GET /fixture.json HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n"
    body = b'{"fixture":"ioswine-loopback-v1"}'
    reply = (b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
             b"Content-Length: %d\r\n\r\n" % len(body)) + body
    if session:
        request = b"GET /fixture.json HTTP/1.1\r\n"
    return server(request, reply, ipv6, session=session, hostname="localhost" if named else None)


@contextmanager
def dnssd_provider(regtype="_int_probe._tcp", *, withdraw=True, publish=True, require_txt=False,
                   target_name="localhost", publish_srv=True, srv_port=None):
    """Authoritative DNS-SD data for a disposable TCP listener on loopback."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as dns, socket.create_server(("127.0.0.1", 0)) as endpoint:
        dns.bind(("127.0.0.1", 0))
        dns.settimeout(.1)
        stop = threading.Event()
        requests, errors = {}, []
        owner = b"".join(bytes([len(part)]) + part.encode("ascii") for part in regtype.split("."))
        owner += b"\x05local\0"
        question = owner + struct.pack("!HH", 12, 1)
        label = b"iNT Loopback Probe"
        txt_data = bytes([14]) + b"Model=TestNode" + bytes([7]) + b"Blob=" + bytes([0, 255])
        queried_txt = False
        target = bytes([len(label)]) + label + b"\xc0\x0c"
        ptr = b"\xc0\x0c" + struct.pack("!HHIH", 12, 1, 5, len(target)) + target
        full_name = bytes([len(label)]) + label + owner
        host = b"".join(bytes([len(part)]) + part.encode("ascii") for part in target_name.split(".")) + b"\0"
        srv_data = struct.pack("!HHH", 0, 0, srv_port or endpoint.getsockname()[1]) + host
        srv = full_name + struct.pack("!HHIH", 33, 1, 5, len(srv_data)) + srv_data
        srv_question = full_name + struct.pack("!HH", 33, 1)
        txt_question = full_name + struct.pack("!HH", 16, 1)
        txt = full_name + struct.pack("!HHIH", 16, 1, 5, len(txt_data)) + txt_data
        addr = host + struct.pack("!HHIH", 1, 1, 5, 4) + b"\x7f\0\0\x01"

        def respond():
            nonlocal queried_txt
            while not stop.is_set():
                try:
                    data, peer = dns.recvfrom(1472)
                except TimeoutError:
                    continue
                try:
                    if peer[0] != "127.0.0.1" or data[2:12] != struct.pack("!HHHHH", 0, 1, 0, 0, 0):
                        raise AssertionError("unexpected query from host")
                    if data[12:] == question:
                        key = (peer, 12)
                        requests[key] = requests.get(key, 0) + 1
                        present = publish and (not withdraw or
                                               (not queried_txt if require_txt else requests[key] == 1))
                        records = ptr + (srv if publish_srv else b"") + txt + addr if present else b""
                        counts = (int(present), 0, 2 + int(publish_srv) if present else 0)
                        if require_txt and not present:
                            queried_txt = False  # Allow a new browse after the withdrawal.
                    elif data[12:] == txt_question:
                        key = (peer, 16)
                        requests[key] = requests.get(key, 0) + 1
                        records = txt
                        counts = (1, 0, 0)
                        queried_txt = True
                    elif data[12:] == srv_question:
                        key = (peer, 33)
                        requests[key] = requests.get(key, 0) + 1
                        records = srv if publish_srv else b""
                        counts = (int(publish_srv), 0, 0)
                    else:
                        raise AssertionError(f"unexpected DNS question {data[12:]!r}")
                    dns.sendto(data[:2] + struct.pack("!HHHHH", 0x8400, 1, *counts)
                               + data[12:] + records, peer)
                except (OSError, AssertionError) as error:
                    errors.append(error)
                    return

        worker = threading.Thread(target=respond)
        worker.start()
        try:
            yield str(dns.getsockname()[1]), requests
        finally:
            stop.set()
            worker.join()
        if errors:
            raise errors[0]


class Network(unittest.TestCase):
    def guest(self, name, *args, mode="loopback", system=False, timeout=15000, code=0, env=None):
        cmd = [HOST, "--trace", "--timeout-ms", str(timeout)]
        if mode is not None:
            cmd.extend(["--network", mode])
        if system:
            cmd.extend(["--sysroot", SYSROOT])
        p = subprocess.run([*cmd, BUILD / name, *args], capture_output=True, timeout=30, env=env)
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

    def test_scoped_loopback_connectx(self):
        for ipv6, scope in ((False, "4s"), (True, "6s")):
            with self.subTest(scope=scope), server(HTTP, RESPONSE, ipv6) as port:
                result = self.guest("internet", port, scope)
                self.assertEqual(result.stdout, b"internet ok\n")
                self.assertIn(b"connectx lo0", result.stderr)

    def test_connected_udp(self):
        for family, address, argument in ((socket.AF_INET, "127.0.0.1", "4u"), (socket.AF_INET6, "::1", "6u")):
            with self.subTest(address=address), socket.socket(family, socket.SOCK_DGRAM) as server:
                server.bind((address, 0))
                server.settimeout(4)
                packets = []

                def respond():
                    try:
                        for _ in range(2):
                            packet, peer = server.recvfrom(64)
                            packets.append(packet)
                        for reply in (b"abcdefgh", b"", b"end"):
                            server.sendto(reply, peer)
                    except TimeoutError:
                        return

                thread = threading.Thread(target=respond)
                thread.start()
                try:
                    self.guest("internet", str(server.getsockname()[1]), argument, timeout=6000)
                finally:
                    thread.join()
                self.assertEqual(packets, [b"packet", b""])

    def test_local_wakeup_pair(self):
        p = self.guest("socketpair")
        self.assertEqual(p.stdout, b"socketpair ok\n")

    def test_classic_kqueue(self):
        p = self.guest("kqread")
        self.assertEqual(p.stdout, b"kqread ok\n")
        self.assertIn(b"kevent[363]", p.stderr)
        self.assertIn(b"kevent64[369]", p.stderr)

    def test_network_policy(self):
        p = self.guest("necp")
        self.assertEqual(p.stdout, b"necp ok\n")

    def test_local_dns_service(self):
        for args in ([], ["fixture.deep.localhost.", "127.0.0.1"], ["--blocked", "remote.example"]):
            with self.subTest(args=args):
                p = self.guest("dnssd", *args)
                self.assertEqual(p.stdout, b"dnssd ok\n")
                self.assertIn(b"/var/run/mDNSResponder", p.stderr)
                self.assertNotIn(b"dns=windows", p.stderr)

    def test_local_dns_browse_and_cancel(self):
        key = "INT_DNSSD_LOOPBACK_PORT"
        env = os.environ.copy()
        env.pop(key, None)
        result = self.guest("dnssd", "--browse", "0", env=env)
        self.assertEqual(result.stdout, b"dnssd ok\n")
        with dnssd_provider(require_txt=True) as (port, requests):
            env[key] = port
            result = self.guest("dnssd", "--browse", "0", mode="client", env=env)
            self.assertEqual(result.stdout, b"dnssd ok\n")
            self.assertFalse(requests)
            result = self.guest("dnssd", "--browse", "1", env=env)
            self.assertEqual(result.stdout, b"dnssd ok\n")
            self.assertEqual(sorted(count for (_, qtype), count in requests.items() if qtype == 16), [1, 1])
            ptr = [count for (_, qtype), count in requests.items() if qtype == 12]
            self.assertEqual(len(ptr), 2)
            self.assertTrue(all(count >= 2 for count in ptr))

    def test_local_dns_resolve(self):
        key = "INT_DNSSD_LOOPBACK_PORT"
        env = os.environ.copy()
        env.pop(key, None)
        self.assertEqual(self.guest("dnssd", "--resolve", "disabled", env=env).stdout, b"dnssd ok\n")
        with socket.create_server(("127.0.0.1", 0)) as endpoint:
            port = str(endpoint.getsockname()[1])
            with dnssd_provider(withdraw=False, srv_port=int(port)) as (provider, requests):
                env[key] = provider
                self.assertEqual(self.guest("dnssd", "--resolve", "disabled", mode="client", env=env).stdout,
                                 b"dnssd ok\n")
                self.assertFalse(requests)
                p = self.guest("dnssd", "--resolve", port, env=env)
                self.assertEqual(p.stdout, b"dnssd ok\n")
                self.assertIn(f"dns=resolve done status=0 port={port}".encode(), p.stderr)
                self.assertNotIn(b"dns=windows", p.stderr)
                self.assertEqual(sorted(kind for _, kind in requests), [12, 16, 33])
        for options, expected, kinds in (
            (dict(publish=False), "missing", [12]),
            (dict(publish_srv=False), "missing", [12, 16, 33]),
            (dict(target_name="outside.example"), "outside", [12, 16, 33]),
        ):
            with self.subTest(options=options), dnssd_provider(withdraw=False, **options) as (provider, requests):
                env[key] = provider
                p = self.guest("dnssd", "--resolve", expected, env=env)
                self.assertEqual(p.stdout, b"dnssd ok\n")
                self.assertNotIn(b"dns=windows", p.stderr)
                self.assertEqual(sorted(kind for _, kind in requests), kinds)

    def machine_name(self):
        # No public DNS dependency. Compare the local computer's A records
        # with Windows and never connect to the returned addresses.
        name = socket.gethostname()
        if not re.fullmatch(r"[a-zA-Z0-9_-]+", name) or name.lower() == "localhost":
            self.skipTest("requires a non-localhost computer name in ASCII")
        try:
            local = socket.getaddrinfo(name, None, socket.AF_INET, socket.SOCK_STREAM)
        except socket.gaierror:
            self.skipTest("no IPv4 address for this computer name")
        return name, local[0][4][0]

    def test_windows_dns_service(self):
        p = self.guest("dnssd", *self.machine_name(), mode="client")
        self.assertEqual(p.stdout, b"dnssd ok\n")
        self.assertIn(b"dns=windows op=15 families=1", p.stderr)
        self.assertIn(b"dns=windows op=8 families=1", p.stderr)
        self.assertGreaterEqual(p.stderr.count(b"dns=complete"), 2)
        self.assertNotIn(b"connectx[447]", p.stderr)

    def test_libsystem_dns(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        name, addr = self.machine_name()
        p = self.guest("interfaces", name, addr, mode="client", system=True)
        self.assertEqual(p.stdout, b"interfaces ok\n")
        self.assertIn(b"kevent[363]", p.stderr)
        self.assertIn(b"dns=windows op=8", p.stderr)
        self.assertRegex(p.stderr, rb"dns=complete count=[1-9]\d* error=0")
        self.assertNotIn(b"connectx[447]", p.stderr)
        blocked = self.guest("interfaces", name, addr, system=True, code=22)
        self.assertNotIn(b"dns=windows", blocked.stderr)
        self.assertIn(b"/var/run/mDNSResponder", blocked.stderr)

    def test_client_route(self):
        p = self.guest("necp", "route", mode="client")
        self.assertNotIn(b"socket[97]", p.stderr)
        self.assertNotIn(b"connect", p.stderr)
        if p.stdout == b"route unavailable\n":
            self.assertIn(b"interface=0 mtu=0", p.stderr)
        else:
            self.assertEqual(p.stdout, b"route ok\n")
            self.assertRegex(p.stderr, rb"interface=4 mtu=[1-9]\d*")

    def test_loopback_interface(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        p = self.guest("interfaces", system=True)
        self.assertEqual(p.stdout, b"interfaces ok\n")

    def test_urlsession(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        for endpoint in ("4", "6", "localhost"):
            named = endpoint == "localhost"
            with self.subTest(endpoint=endpoint), json_server(session=True, ipv6=endpoint == "6", named=named) as port:
                p = self.guest("urlsession", port, endpoint, system=True)
                self.assertEqual(p.stdout, b"urlsession ok\n")
                self.assertIn(b"necp_client_action[502]", p.stderr)
                self.assertIn(b"connectx[447]", p.stderr)
                self.assertRegex(p.stderr, rb"filter=-13 [^\r\n]*err=0\)")
                if named:
                    self.assertIn(b"/var/run/mDNSResponder", p.stderr)
                    self.assertIn(b"sendmsg_nocancel[402]", p.stderr)

    def test_urlsession_refused(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        with socket.socket() as unused:
            unused.bind(("127.0.0.1", 0))
            p = self.guest("urlsession", str(unused.getsockname()[1]), system=True, code=9)
            self.assertIn(b"connectx[447]", p.stderr)
            self.assertIn(b"SO_ERROR=61", p.stderr)
            self.assertEqual(p.stdout, b"")

    def test_urlsession_redirect(self):
        if not SYSROOT:
            self.skipTest("requires --sysroot")
        # Force a new connection and a name lookup in the same data task.
        # Both the redirect and the final chunked response arrive in parts.
        request = b"GET /fixture.json HTTP/1.1\r\n"
        chunks = (b'{"fixture":"', b'ioswine-loop', b'back-v1"}')
        response = (b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
                    b"Transfer-Encoding: chunked\r\n\r\n" +
                    b"".join(b"%x\r\n" % len(c) + c + b"\r\n" for c in chunks) + b"0\r\n\r\n")
        # At 251 bytes the endpoint is truncated, but the domain TLV has
        # the whole name. Only the complete name identifies the suffix.
        long_name = ".".join(["a" * 60] * 3 + ["b" * 58, "localhost"])
        for name in ("localhost", long_name):
            with self.subTest(length=len(name)), server(request, response, session=True, hostname=name) as target:
                redirect = (b"HTTP/1.1 302 Found\r\nConnection: close\r\nContent-Length: 0\r\n"
                            b"Location: http://%s:%s/fixture.json\r\n\r\n" % (name.encode(), target.encode()))
                with server(request, redirect, session=True) as source:
                    p = self.guest("urlsession", source, system=True)
                    self.assertEqual(p.stdout, b"urlsession ok\n")
                    self.assertGreaterEqual(p.stderr.count(b"connectx[447]"), 2)
                    self.assertIn(b"/var/run/mDNSResponder", p.stderr)
                    self.assertNotIn(b"dns=windows", p.stderr)
                    if name == long_name:
                        self.assertIn(b"tlv=201/255 af=0", p.stderr)
                        self.assertIn(b"tlv=3/252", p.stderr)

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
