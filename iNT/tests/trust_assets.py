"""Check a local iPhone14,7 24C69 extraction offline. No certificate trust is granted."""
import argparse
import hashlib
from pathlib import Path
import plistlib
import struct

DEFAULT = Path(__file__).resolve().parents[1] / ".cache/sysroot"
TRUSTD = "1cb6260513394bc9954934980d4ff4f87c24929b5e276476da923d817245d57f"
LAUNCH = "7e1801383193e8fcfb1528b3695f4452ce065f3ed34e8acf64a7af0925ecbf92"
BUNDLE = "cc1aa9c2832336159d956b8e516483e9517646e97f8b8d22f8eaddd4cfc049a6"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    require(path.is_file() and not path.is_symlink(), f"expected a regular file at {path}")
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").digest()


def check_launch(root):
    daemon = root / "usr/libexec/trustd"
    plist = root / "System/Library/LaunchDaemons/com.apple.trustd.plist"
    require(digest(daemon).hex() == TRUSTD, f"unexpected 24C69 executable at {daemon}")
    require(digest(plist).hex() == LAUNCH, f"unexpected 24C69 launch configuration at {plist}")
    job = plistlib.loads(plist.read_bytes())
    require(job["Label"] == "com.apple.trustd" and job["ProgramArguments"] == ["/usr/libexec/trustd"],
            "unexpected trustd launch arguments")
    require(job["UserName"] == job["GroupName"] == "_trustd", "unexpected trustd service identity")
    require(job["MachServices"] == {"com.apple.trustd": True}, "unexpected trustd Mach services")


def check_bundle(bundle):
    # Pin each relative POSIX path, NUL, then the raw SHA-256 in sorted path order.
    # The captured _CodeSignature/CodeSignature is empty. The digest checks the
    # local extraction against this build without claiming signature verification.
    counts = {"": 19, "Anchors": 329, "ValidProduction": 2,
              "ValidProduction/ValidCacheFiles": 35, "_CodeSignature": 4}
    files = {}
    for folder, count in counts.items():
        directory = bundle / folder
        require(directory.is_dir() and not directory.is_symlink() and not directory.is_junction(),
                f"expected a directory at {directory}")
        before = len(files)
        for path in directory.iterdir():
            name = path.relative_to(bundle).as_posix()
            if name in counts:
                continue
            sha = files[name] = digest(path)
            if folder == "Anchors":
                require(path.name == sha.hex().upper() + ".cer", f"anchor SHA-256 mismatch for {name}")
            if folder == "ValidProduction/ValidCacheFiles":
                require(path.name == sha.hex() + ".CRLFilter", f"filter SHA-256 mismatch for {name}")
        require(len(files) - before == count, f"expected {count} files in {directory}")
    tree = hashlib.sha256()
    for name, sha in sorted(files.items()):
        tree.update(name.encode() + b"\0" + sha)
    require(tree.hexdigest() == BUNDLE, f"unexpected 24C69 Certificates.bundle digest {tree.hexdigest()}")
    info = plistlib.loads((bundle / "Info.plist").read_bytes())
    require(info["CFBundleIdentifier"] == "com.apple.Certificates" and info["CFBundleVersion"] == "2026111800",
            "unexpected Certificates.bundle version")
    return {sha.hex().upper() for name, sha in files.items() if name.startswith("Anchors/")}


def check_anchors(bundle, hashes):
    groups = plistlib.loads((bundle / "Anchors.plist").read_bytes())
    rows = [(key, item) for key, group in groups.items() for item in group]
    require(len(groups) == 322 and len(rows) == 361, "unexpected anchor group or policy count")
    require({item["sha2"] for _, item in rows} == hashes, "Anchors.plist and Anchors/*.cer disagree")

    # The binary table contains only system roots. Other policy rows include
    # platform, custom and test anchors, sometimes sharing a certificate.
    system = {(key, item["sha2"]) for key, item in rows if item["type"] == "system"}
    index = (bundle / "certsIndex.data").read_bytes()
    table = (bundle / "certsTable.data").read_bytes()
    require(len(system) == 152 and len(index) == 24 * len(system), "unexpected system anchor count")
    cursor = 0
    for key, offset in struct.iter_unpack("<20sI", index):
        require(offset == cursor, "unexpected certificate table offset")
        length, size = struct.unpack_from("<II", table, offset)
        cursor += length
        require(0 < size <= length - 8 and cursor <= len(table), "invalid certificate table record")
        sha = hashlib.sha256(table[offset + 8:offset + 8 + size]).hexdigest().upper()
        entry = (key.hex().upper(), sha)
        require(entry in system, f"unknown or repeated system anchor {sha}")
        system.remove(entry)
    require(not system and cursor == len(table), "incomplete certificate table")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", type=Path, default=DEFAULT, help="output of trust.paths extraction")
    root = parser.parse_args().root
    bundle = root / "System/Library/Security/Certificates.bundle"
    try:
        check_launch(root)
        check_anchors(bundle, check_bundle(bundle))
    except (OSError, ValueError, KeyError, struct.error, plistlib.InvalidFileException) as error:
        parser.exit(1, f"trust assets check failed: {error}\n")
    print("24C69 trustd and launch job OK, 389 bundle files, 329 certificates, 152 system anchors")


if __name__ == "__main__":
    main()
