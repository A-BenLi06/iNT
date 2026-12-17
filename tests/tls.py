# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
# Adapted from ioswine 6abc931e tests/apps/NetProbe/https_fixture.py.
"""Exercise Security.framework and URLSession with a private, temporary CA on loopback."""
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
from tools.ipa import default_host, location
from trust_negative import negative_chains

IP = "127.0.0.1"
BODY = b'{"fixture":"ioswine-loopback-v1"}\n'
RESPONSE = (b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
            b"Content-Length: %d\r\n\r\n" % len(BODY) + BODY)


def openssl_path():
    git_ssl = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Git/usr/bin/openssl.exe"
    openssl = git_ssl if git_ssl.is_file() else shutil.which("openssl")
    if not openssl:
        raise FileNotFoundError("Install Git for Windows or put OpenSSL 3+ on PATH")
    return openssl


def make_contexts(directory, *, intermediate=False):
    openssl = openssl_path()
    # No AIA or revocation URLs. Neither client loads the system trust store.
    (directory / "empty.cnf").touch()
    req = [openssl, "req", "-config", "empty.cnf", "-x509", "-newkey", "ec", "-batch",
           "-pkeyopt", "ec_paramgen_curve:P-256", "-noenc", "-sha256", "-days", "2"]
    subprocess.run(req + ["-subj", "/CN=NetProbe test root", "-keyout", "ca.key", "-out", "ca.pem",
                          "-addext", "subjectKeyIdentifier=hash",
                          "-addext", f"basicConstraints=critical,CA:TRUE,pathlen:{int(intermediate)}",
                          "-addext", "keyUsage=critical,keyCertSign"], cwd=directory, check=True, timeout=10)
    issuer = "ca"
    if intermediate:
        issuer = "issuer"
        subprocess.run(req + ["-subj", "/CN=NetProbe issuing CA", "-keyout", "issuer.key", "-out", "issuer.pem",
                              "-CA", "ca.pem", "-CAkey", "ca.key", "-addext", "subjectKeyIdentifier=hash",
                              "-addext", "authorityKeyIdentifier=keyid:always",
                              "-addext", "basicConstraints=critical,CA:TRUE,pathlen:0",
                              "-addext", "keyUsage=critical,keyCertSign"], cwd=directory, check=True, timeout=10)
    subprocess.run(req + ["-subj", "/CN=NetProbe loopback", "-keyout", "server.key", "-out", "server.pem",
                          "-CA", f"{issuer}.pem", "-CAkey", f"{issuer}.key", "-addext", "basicConstraints=critical,CA:FALSE",
                          "-addext", "authorityKeyIdentifier=keyid:always", "-addext", "keyUsage=critical,digitalSignature",
                          "-addext", "extendedKeyUsage=serverAuth", "-addext", f"subjectAltName=IP:{IP},DNS:localhost"],
                   cwd=directory, check=True, timeout=10)
    server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    if intermediate:
        with (directory / "server.pem").open("ab") as chain:
            chain.write((directory / "issuer.pem").read_bytes())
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
            cls.leaf, cls.ca = (ssl.PEM_cert_to_DER_cert((Path(directory) / filename).read_text("ascii"))
                                for filename in ("server.pem", "ca.pem"))
        cls.negative = negative_chains(openssl_path())

    def guest(self, program, *args, leaf=None, ca=None):
        # Expose only public DER. Keys and PEM files never enter the guest home.
        with TemporaryDirectory(prefix="iuwp-guest-tls-") as temp:
            home = Path(temp)
            for sub in ("tmp", "Documents", "Library/Caches", "Library/Preferences"):
                (home / sub).mkdir(parents=True, exist_ok=True)
            for name, data in (("leaf", leaf), ("ca", ca)):
                if data:
                    (home / "Documents" / f"{name}.der").write_bytes(data)
            cmd = [HOST, "--sysroot", SYSROOT, "--trace", "--timeout-ms", "20000", "--home", home]
            if program == "urlsession":
                cmd.extend(["--network", "loopback"])
            return subprocess.run([*cmd, ROOT / "build" / program, *args], capture_output=True, timeout=30)

    def test_security_framework(self):
        for mode, verdict, code in (("ca", "trusted", 0), ("wrong", "wrong-host", -67602),
                                    ("expired", "expired", -67818), ("default", "missing-issuer", -25318)):
            with self.subTest(mode=mode):
                p = self.guest("trust", mode, leaf=self.leaf, ca=None if mode == "default" else self.ca)
                self.assertEqual(p.returncode, 0, (p.stdout, p.stderr[-1200:]))
                self.assertIn(f" trust={verdict} decode=6 ".encode(), p.stderr)
                self.assertIn(f"mode={mode} accepted={int(not code)} ".encode(), p.stdout)
                self.assertIn(f" code={code}\n".encode(), p.stdout)

    def test_invalid_chains(self):
        for case, (leaf, ca) in self.negative.items():
            with self.subTest(case=case):
                # Mode ca returns 4 when SecTrust rejected the supplied chain.
                p = self.guest("trust", "ca", leaf=leaf, ca=ca)
                self.assertEqual(p.returncode, 4, (p.stdout, p.stderr[-1200:]))
                self.assertIn(b"accepted=0 domain=NSOSStatusErrorDomain", p.stdout)
                self.assertRegex(p.stderr, rb" trust=(invalid|wrong-host|unknown-root|missing-issuer) decode=6 ")
                self.assertNotIn(b" trust=trusted ", p.stderr)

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

    def test_urlsession_with_private_ca(self):
        for mode, sni in (("tlsCA", "localhost"), ("tlsCA4", None)):
            with self.subTest(mode=mode):
                def guest(port):
                    return self.guest("urlsession", str(port), mode, ca=self.ca)

                p, hellos, negotiated = fixture(self.server, guest, named=bool(sni))
                self.assertEqual(p.returncode, 0, (p.stdout, p.stderr[-1200:]))
                self.assertEqual(hellos, [sni])
                self.assertEqual(negotiated, ["TLSv1.3"])
                self.assertIn(b" trust=trusted decode=6 certs=1 anchors=1 ", p.stderr)
                self.assertEqual(p.stdout, b"urlsession ok\n")

    def test_server_supplied_intermediate(self):
        with TemporaryDirectory(prefix="iuwp-chain-") as directory:
            server, trusted = make_contexts(Path(directory), intermediate=True)
            ca = ssl.PEM_cert_to_DER_cert((Path(directory) / "ca.pem").read_text("ascii"))
        reply, _, _ = fixture(server, lambda port: python_client(trusted, "localhost", port))
        self.assertEqual(reply, (200, BODY))
        p, _, negotiated = fixture(server, lambda port: self.guest("urlsession", str(port), "tlsCA", ca=ca),
                                   named=True)
        self.assertEqual(p.returncode, 0, (p.stdout, p.stderr[-1200:]))
        self.assertEqual(negotiated, ["TLSv1.3"])
        self.assertIn(b" trust=trusted decode=6 certs=2 anchors=1 ", p.stderr)
        self.assertEqual(p.stdout, b"urlsession ok\n")

    def test_installed_app_does_not_retain_trust(self):
        from ipa import package

        with TemporaryDirectory(prefix="iuwp-installed-tls-") as directory:
            library = Path(directory) / "apps"
            ipa = Path(directory) / "Session.ipa"
            identifier = "org.iuwp.tls"
            package(ipa, identifier, image=(ROOT / "build/urlsession").read_bytes())
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
            subprocess.run([*cli, "install", ipa], capture_output=True, timeout=20, check=True)
            documents = location(library, identifier) / "data" / "Documents"
            (documents / "ca.der").write_bytes(self.ca)
            # Same installation and public DER on disk. Only the first
            # challenge explicitly adds it to the per-connection policy.
            for mode, code in (("tlsCA", 0), ("tls", 10)):
                def guest(port):
                    cmd = [*cli, "run", "--host", HOST, "--sysroot", SYSROOT, "--network", "loopback",
                           "--timeout-ms", "20000", identifier, str(port), mode]
                    return subprocess.run(cmd, capture_output=True, timeout=30)

                p, hellos, negotiated = fixture(self.server, guest, named=True)
                self.assertEqual(p.returncode, code, (p.stdout, p.stderr[-1200:]))
                self.assertEqual(p.stdout, b"" if code else b"urlsession ok\n")
                self.assertTrue(hellos)
                self.assertEqual(set(hellos), {"localhost"})
                self.assertEqual(negotiated, [] if code else ["TLSv1.3"])

    def test_urlsession_rejects_private_ca(self):
        wrong_ca = self.negative["client-eku"][1]
        for mode, sni, ca in (("tls", "localhost", None), ("tls4", None, None), ("tlsCA", "localhost", wrong_ca)):
            with self.subTest(mode=mode):
                def guest(port):
                    return self.guest("urlsession", str(port), mode, ca=ca)

                process, hellos, negotiated = fixture(self.server, guest, named=bool(sni))
                self.assertFalse(negotiated, f"guest completed TLS: {negotiated}")
                self.assertTrue(hellos, "no parsed ClientHello")
                self.assertEqual(set(hellos), {sni})
                # Default policy returns -1202. The custom delegate cancels on a failed evaluation.
                self.assertEqual(process.returncode, 5 if ca else 10, process.stderr[-2500:].decode(errors="replace"))
                self.assertNotIn(b" trust=trusted ", process.stderr)
                self.assertRegex(process.stderr, rb" trust=(missing-issuer|invalid|unknown-root) decode=6 ")
                self.assertEqual(process.stdout, b"")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    options, rest = parser.parse_known_args()
    HOST, SYSROOT = options.host, options.sysroot
    unittest.main(argv=[sys.argv[0], *rest])
