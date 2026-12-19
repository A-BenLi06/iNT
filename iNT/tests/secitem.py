"""Run ioswine's pinned KeychainProbe against this process-local SecItem store."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from ioswine_probe import ROOT, build
from tls import openssl_path

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host, prepare_data


def within_one_process(source):
    # Run the original seed and verify routines without changing their checks.
    # Their upstream disk store survives a process. This store is memory only.
    source = source.replace("int main(int argc, char **argv)", "static int probe(int argc, char **argv)", 1)
    return source + r"""
extern NSString *const kSecClassIdentity, *const kSecReturnRef, *const kSecMatchPolicy, *const kSecAttrAccessGroup;
extern const void *SecPolicyCreateSSL(_Bool, const void *);
int main(int argc, char **argv) {
    @autoreleasepool {
        id policy = (__bridge_transfer id)SecPolicyCreateSSL(0, 0);
        const void *item = 0;
        NSDictionary *identity = @{kSecClass:kSecClassIdentity, kSecMatchLimit:kSecMatchLimitOne,
                                   kSecReturnRef:(__bridge id)kCFBooleanTrue, kSecMatchPolicy:policy};
        if (!status("empty identity", SecItemCopyMatching(identity, &item), -25300) || item) return 3;
        printf("KeychainProbe: PASS empty identity\n");
        if (argc > 1 && !strcmp(argv[1], "isolated")) return probe(argc, argv);
        char *seed[] = {"KeychainProbe", "seed"}, *verify[] = {"KeychainProbe", "verify"};
        if (probe(2, seed)) return 1;
        NSDictionary *differentGroup = @{kSecClass:kSecClassGenericPassword, kSecAttrAccount:@"fixture",
                                         kSecAttrService:@"ioswine.082", kSecAttrAccessGroup:@"other.app"};
        if (!status("explicit access group", SecItemCopyMatching(differentGroup, &item), -50) || item) return 4;
        printf("KeychainProbe: PASS explicit access group\n");
        if (probe(2, verify)) return 1;
        // Leave one real item behind; isolated mode must miss it even when
        // restarted with the same application data root.
        return probe(2, seed);
    }
}
"""

def check_pkcs12(source):
    source = source.replace("int main(int argc, char **argv)", "static int probe(int argc, char **argv)", 1)
    return source + r"""
extern NSString *const kSecImportExportPassphrase, *const kSecImportItemIdentity, *const kSecImportItemTrust;
extern NSString *const kSecValueRef, *const kSecClassIdentity, *const kSecReturnRef, *const kSecMatchPolicy;
extern const void *const kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256;
extern int SecPKCS12Import(const void *, const void *, const void **);
extern int SecIdentityCopyCertificate(const void *, const void **);
extern int SecIdentityCopyPrivateKey(const void *, const void **);
extern const void *SecCertificateCopyData(const void *);
extern const void *SecCertificateCopyKey(const void *);
extern const void *SecKeyCreateSignature(const void *, const void *, const void *, const void **);
extern _Bool SecKeyVerifySignature(const void *, const void *, const void *, const void *, const void **);
extern _Bool SecTrustEvaluateWithError(const void *, const void **);
extern const void *SecPolicyCreateSSL(_Bool, const void *);
extern void CFRelease(const void *);

@interface NSData (IdentityFixture)
- (_Bool)isEqualToData:(NSData *)other;
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        NSDictionary *query = @{kSecClass:kSecClassIdentity, kSecMatchLimit:kSecMatchLimitOne,
                                 kSecReturnRef:(__bridge id)kCFBooleanTrue};
        const void *match = 0;
        if (!status("no previous identity", SecItemCopyMatching(query, &match), -25300) || match) return 8;
        if (argc > 1 && !strcmp(argv[1], "isolated")) {
            printf("KeychainProbe: PASS identity is process-local\n");
            return 0;
        }
        NSData *p12 = [NSData dataWithContentsOfFile:@"/Data/Documents/fixture.p12"];
        NSData *expected = [NSData dataWithContentsOfFile:@"/Data/Documents/fixture.der"];
        if (![p12 length] || ![expected length]) return 1;
        NSDictionary *options = @{kSecImportExportPassphrase:@"fixture-password"};
        const void *raw = 0;
        if (!status("PKCS#12 import", SecPKCS12Import((__bridge const void *)p12,
                    (__bridge const void *)options, &raw), 0) || !raw) return 2;
        NSArray *items = (__bridge_transfer NSArray *)raw;
        if ([items count] != 1) return 3;
        NSDictionary *item = [items objectAtIndex:0];
        id identity = [item objectForKey:kSecImportItemIdentity];
        id trust = [item objectForKey:kSecImportItemTrust];
        if (!identity || !trust) return 4;
        const void *cert = 0;
        if (!status("identity certificate", SecIdentityCopyCertificate(
                    (__bridge const void *)identity, &cert), 0) || !cert) return 5;
        NSData *actual = (__bridge_transfer NSData *)SecCertificateCopyData(cert);
        if (![actual isEqualToData:expected]) return 6;
        // Import permits using a local identity. The self-signed fixture has
        // no installed or explicit trust anchor and must fail evaluation.
        if (SecTrustEvaluateWithError((__bridge const void *)trust, 0)) return 7;
        printf("KeychainProbe: PASS imported untrusted identity\n");
        if (!status("add only certificate", SecItemAdd(@{kSecValueRef:(__bridge id)cert}, 0), 0)) return 9;
        CFRelease(cert);
        if (!status("no matching private key", SecItemCopyMatching(query, &match), -25300) || match) return 10;
        if (!status("add original identity", SecItemAdd(@{kSecValueRef:identity}, 0), 0)) return 11;
        if (!status("duplicate identity", SecItemAdd(@{kSecValueRef:identity}, 0), -25299)) return 12;
        if (!status("copy identity", SecItemCopyMatching(query, &match), 0) || !match) return 13;
        const void *privateKey = 0, *restoredCert = 0;
        if (SecIdentityCopyPrivateKey(match, &privateKey) || !privateKey ||
            SecIdentityCopyCertificate(match, &restoredCert) || !restoredCert) return 14;
        actual = (__bridge_transfer NSData *)SecCertificateCopyData(restoredCert);
        if (![actual isEqualToData:expected]) return 15;
        const void *publicKey = SecCertificateCopyKey(restoredCert);
        const void *algorithm = kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256;
        NSData *message = [NSData dataWithBytes:"roundtrip" length:9];
        const void *messageData = (__bridge const void *)message;
        const void *signature = SecKeyCreateSignature(privateKey, algorithm, messageData, 0);
        if (!signature || !publicKey || !SecKeyVerifySignature(publicKey, algorithm, messageData, signature, 0))
            return 16;
        CFRelease(signature);
        CFRelease(publicKey);
        CFRelease(restoredCert);
        CFRelease(privateKey);
        CFRelease(match);
        match = 0;
        id policy = (__bridge_transfer id)SecPolicyCreateSSL(0, 0);
        NSDictionary *filtered = @{kSecClass:kSecClassIdentity, kSecReturnRef:(__bridge id)kCFBooleanTrue,
                                    kSecMatchPolicy:policy};
        if (!status("unsupported identity policy", SecItemCopyMatching(filtered, &match), -4) || match) return 17;
        printf("KeychainProbe: PASS native identity round trip\n");
        return 0;
    }
}
"""


def make_pkcs12(directory, documents):
    openssl = openssl_path()
    (directory / "empty.cnf").touch()
    # Match the legacy container format used by UTM Remote and retain the
    # temporary private key only in this test's isolated directory.
    req = [openssl, "req", "-config", "empty.cnf", "-x509", "-newkey", "rsa:4096",
           "-batch", "-noenc", "-sha256", "-days", "2", "-subj", "/CN=iNT import fixture",
           "-addext", "extendedKeyUsage=clientAuth", "-keyout", "key.pem", "-out", "cert.pem"]
    p12 = [openssl, "pkcs12", "-export", "-legacy"]
    modules = Path(openssl).parent.parent / "lib/ossl-modules"
    if (modules / "legacy.dll").is_file():
        p12 += ["-provider-path", modules]
    p12 += ["-inkey", "key.pem", "-in", "cert.pem", "-keypbe", "PBE-SHA1-3DES",
            "-certpbe", "PBE-SHA1-RC2-40", "-macalg", "sha1", "-passout", "pass:fixture-password",
            "-out", documents / "fixture.p12"]
    der = [openssl, "x509", "-in", "cert.pem", "-outform", "DER", "-out", documents / "fixture.der"]
    for command in (req, p12, der):
        subprocess.run(command, cwd=directory, capture_output=True, check=True, timeout=15)


class Keychain(unittest.TestCase):
    def test_pkcs12_import_with_native_trustd(self):
        if not (options.sysroot / "usr/libexec/trustd").is_file():
            self.skipTest("requires a sysroot with the original trustd")
        with tempfile.TemporaryDirectory(prefix="int-p12-") as folder:
            root = Path(folder)
            app = build(options.ioswine, root, "KeychainProbe", adapt_source=check_pkcs12,
                        foundation="apps/NetProbe/Foundation.tbd", core_foundation="libsys/CoreFoundation.tbd",
                        local_stubs=[ROOT / "tests/system/secitem.tbd"])
            data = prepare_data(root)
            make_pkcs12(root, data / "Documents")
            command = [options.host, "--trace", "--network", "off", "--timeout-ms", "30000",
                       "--instruction-limit", "2000000000",
                       "--sysroot", options.sysroot, "--home", data, app]
            result = subprocess.run(command, capture_output=True, timeout=35)
            self.assertEqual(result.returncode, 0, (result.stdout, result.stderr[-3000:]))
            self.assertEqual(result.stdout.splitlines(), [b"KeychainProbe: PASS imported untrusted identity",
                                                         b"KeychainProbe: PASS native identity round trip"])
            self.assertIn(b"trustd op8 decode=7 certs=1", result.stderr)
            self.assertIn(b"trustd delivered ticket=", result.stderr)
            result = subprocess.run([*command, "isolated"], capture_output=True, timeout=35)
            self.assertEqual((result.returncode, result.stdout.splitlines()),
                             (0, [b"KeychainProbe: PASS identity is process-local"]), result.stderr[-3000:])

    def test_identity_missing_and_private_memory_store(self):
        with tempfile.TemporaryDirectory(prefix="int-keychain-") as folder:
            root = Path(folder)
            app = build(options.ioswine, root, "KeychainProbe", adapt_source=within_one_process,
                        foundation="apps/NetProbe/Foundation.tbd", core_foundation="libsys/CoreFoundation.tbd",
                        local_stubs=[ROOT / "tests/system/secitem.tbd"])
            data = prepare_data(root)
            command = [options.host, "--trace", "--network", "off", "--timeout-ms", "30000",
                       "--sysroot", options.sysroot, "--home", data, app]
            result = subprocess.run(command, capture_output=True, timeout=35)
            self.assertEqual(result.returncode, 0, result.stderr[-2000:])
            self.assertEqual(result.stdout.splitlines(), [b"KeychainProbe: PASS empty identity",
                             b"KeychainProbe: PASS seed", b"KeychainProbe: PASS explicit access group",
                             b"KeychainProbe: PASS verify", b"KeychainProbe: PASS seed"])
            result = subprocess.run([*command, "isolated"], capture_output=True, timeout=35)
            self.assertEqual((result.returncode, result.stdout.splitlines()),
                             (0, [b"KeychainProbe: PASS empty identity", b"KeychainProbe: PASS isolated"]),
                             result.stderr[-2000:])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    options, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
