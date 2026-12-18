"""Run ioswine's pinned KeychainProbe against this process-local SecItem store."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from ioswine_probe import ROOT, build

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


class Keychain(unittest.TestCase):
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
