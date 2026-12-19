# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
# Based on tests/tls.py and ioswine 6abc931e tests/apps/NetProbe/https_fixture.py.
"""Private certificate fixtures for SecTrust's localhost server policy."""
from pathlib import Path
import ssl
import subprocess
from tempfile import TemporaryDirectory


def negative_chains(openssl) -> dict[str, tuple[bytes, bytes]]:
    """Return case names mapped to (presented leaf DER, explicit anchor DER)."""
    with TemporaryDirectory(prefix="iuwp-trust-") as temp:
        directory = Path(temp)
        (directory / "empty.cnf").touch()
        req = [openssl, "req", "-config", "empty.cnf", "-x509", "-newkey", "ec", "-batch",
               "-pkeyopt", "ec_paramgen_curve:P-256", "-noenc", "-sha256", "-days", "2"]

        def issue(name, subject, *options):
            pem = directory / f"{name}.pem"
            subprocess.run(req + ["-subj", f"/CN={subject}", "-keyout", f"{name}.key",
                                  "-out", pem.name, *options], cwd=directory, check=True, timeout=10)
            return ssl.PEM_cert_to_DER_cert(pem.read_text(encoding="ascii"))

        ca = ["-addext", "subjectKeyIdentifier=hash", "-addext", "basicConstraints=critical,CA:TRUE,pathlen:0",
              "-addext", "keyUsage=critical,keyCertSign"]
        anchor = issue("anchor", "NetProbe test root", *ca)
        issue("other", "NetProbe test root", *ca)

        def leaf(name, issuer="anchor", *, eku="serverAuth", san=True):
            options = ["-addext", "basicConstraints=critical,CA:FALSE", "-addext", "keyUsage=critical,digitalSignature",
                       "-addext", f"extendedKeyUsage={eku}"]
            if san:
                options += ["-addext", "subjectAltName=DNS:localhost"]
            if issuer:
                # Omit AKI for the namesake CA so the issuer name matches and
                # verification must still reject the signature under the anchor.
                aki = "none" if issuer == "other" else "keyid:always"
                options += ["-CA", f"{issuer}.pem", "-CAkey", f"{issuer}.key",
                            "-addext", f"authorityKeyIdentifier={aki}"]
            return issue(name, "localhost", *options), anchor

        return {
            "same-subject-wrong-key": leaf("wrong", "other"),
            "client-eku": leaf("client", eku="clientAuth"),
            "cn-only": leaf("cn", san=False),
            "self-signed": leaf("self", None),
        }
