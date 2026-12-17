# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
# Adapted from ioswine 6abc931e tests/apps/NetProbe/https_fixture.py.
"""Check rejection of one private-CA HTTPS fixture on Windows loopback.

The guest result does not establish that trusted chains or hostname checks work.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPResponse
import os
from pathlib import Path
import select
import shutil
import socket
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

IP = "127.0.0.1"
BODY = b'{"fixture":"ioswine-loopback-v1"}\n'
RESPONSE = (b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
            b"Content-Length: %d\r\n\r\n" % len(BODY) + BODY)


def make_contexts(directory):
    git_ssl = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Git/usr/bin/openssl.exe"
    openssl = git_ssl if git_ssl.is_file() else shutil.which("openssl")
    if not openssl:
        raise FileNotFoundError("Install Git for Windows or put OpenSSL 3+ on PATH")
    # No AIA or revocation URLs. Neither client loads the system trust store.
    (directory / "empty.cnf").touch()
    req = [openssl, "req", "-config", "empty.cnf", "-x509", "-newkey", "ec", "-batch",
           "-pkeyopt", "ec_paramgen_curve:P-256", "-noenc", "-sha256", "-days", "2"]
    subprocess.run(req + ["-subj", "/CN=NetProbe test root", "-keyout", "ca.key", "-out", "ca.pem",
                          "-addext", "subjectKeyIdentifier=hash", "-addext", "basicConstraints=critical,CA:TRUE,pathlen:0",
                          "-addext", "keyUsage=critical,keyCertSign"], cwd=directory, check=True, timeout=10)
    subprocess.run(req + ["-subj", "/CN=NetProbe loopback", "-keyout", "server.key", "-out", "server.pem",
                          "-CA", "ca.pem", "-CAkey", "ca.key", "-addext", "basicConstraints=critical,CA:FALSE",
                          "-addext", "authorityKeyIdentifier=keyid:always", "-addext", "keyUsage=critical,digitalSignature",
                          "-addext", "extendedKeyUsage=serverAuth", "-addext", f"subjectAltName=IP:{IP},DNS:localhost"],
                   cwd=directory, check=True, timeout=10)
    server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    server.load_cert_chain(directory / "server.pem", directory / "server.key")
    trusted = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    trusted.load_verify_locations(cafile=directory / "ca.pem")
    return server, trusted


def fixture(context, client, *, named=False):
    # Use a fresh listener for each control and guest so receipts cannot mix.
    hellos, negotiated = [], []
    context.sni_callback = lambda sock, name, ctx: hellos.append(name)

    def respond(conn):
        with conn:
            conn.settimeout(10)
            try:
                first = conn.recv(1, socket.MSG_PEEK)
                if not first:  # A cancelled address-family race may send nothing.
                    return
                if first != b"\x16":
                    raise AssertionError(f"expected TLS handshake, received {first!r}")
                tls = context.wrap_socket(conn, server_side=True)
            except (ssl.SSLError, ConnectionResetError, ConnectionAbortedError):
                return  # Certificate rejection can close the socket or send an alert.
            with tls:
                negotiated.append(tls.version())
                request = bytearray()
                while len(request) < 16384 and b"\r\n\r\n" not in request:
                    chunk = tls.recv(4096)
                    if not chunk:
                        return
                    request.extend(chunk)
                if request.startswith(b"GET /fixture.json HTTP/1."):
                    tls.sendall(RESPONSE)

    with ExitStack() as stack:
        v4 = stack.enter_context(socket.socket())
        v4.bind((IP, 0))
        port = v4.getsockname()[1]
        listeners = [v4]
        if named:
            v6 = stack.enter_context(socket.socket(socket.AF_INET6))
            v6.bind(("::1", port))
            listeners.append(v6)
        for listener in listeners:
            listener.listen(4)
        with ThreadPoolExecutor(max_workers=5) as pool:
            result = pool.submit(client, port)
            workers = []
            while True:
                ready, _, _ = select.select(listeners, [], [], .05)
                if not ready and result.done():
                    break
                for listener in ready:
                    conn, _ = listener.accept()
                    workers.append(pool.submit(respond, conn))
            for worker in workers:
                worker.result()
            return result.result(), hellos, negotiated


def python_client(context, name, port):
    # Even wrong.invalid is only a TLS reference name. Always connect by IP.
    with socket.socket() as sock:
        sock.settimeout(5)
        sock.connect((IP, port))
        with context.wrap_socket(sock, server_hostname=name) as tls:
            tls.sendall(f"GET /fixture.json HTTP/1.1\r\nHost: {name}:{port}\r\nConnection: close\r\n\r\n".encode())
            with HTTPResponse(tls) as response:
                response.begin()
                return response.status, response.read()


class TLS(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with TemporaryDirectory(prefix="iuwp-tls-") as directory:
            cls.server, cls.trusted = make_contexts(Path(directory))

    def test_host_controls(self):
        for name in ("localhost", IP):
            with self.subTest(name=name):
                reply, hellos, negotiated = fixture(self.server, lambda port: python_client(self.trusted, name, port))
                self.assertEqual(reply, (200, BODY))
                self.assertEqual(hellos, [None if name == IP else name])
                self.assertEqual(len(negotiated), 1)
        untrusted = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        for context, name, codes in ((untrusted, "localhost", (20, 21)), (self.trusted, "wrong.invalid", (62,))):
            with self.subTest(name=name):
                with self.assertRaises(ssl.SSLCertVerificationError) as failure:
                    fixture(self.server, lambda port: python_client(context, name, port))
                self.assertIn(failure.exception.verify_code, codes)

    def test_urlsession_rejects_private_ca(self):
        for mode, sni in (("tls", "localhost"), ("tls4", None)):
            with self.subTest(mode=mode):
                def guest(port):
                    cmd = [HOST, "--network", "loopback", "--sysroot", SYSROOT, "--timeout-ms", "20000",
                           ROOT / "build/urlsession", str(port), mode]
                    return subprocess.run(cmd, capture_output=True, timeout=25)

                process, hellos, negotiated = fixture(self.server, guest, named=mode == "tls")
                self.assertFalse(negotiated, f"guest completed TLS: {negotiated}")
                self.assertTrue(hellos, "no parsed ClientHello")
                self.assertEqual(set(hellos), {sni})
                # urlsession.m maps NSURLErrorDomain -1202 to exit code 10.
                self.assertEqual(process.returncode, 10, process.stderr[-2500:].decode(errors="replace"))
                self.assertEqual(process.stdout, b"")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    options, rest = parser.parse_known_args()
    HOST, SYSROOT = options.host, options.sysroot
    unittest.main(argv=[sys.argv[0], *rest])
