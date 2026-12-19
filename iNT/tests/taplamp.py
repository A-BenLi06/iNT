"""Build the unchanged ioswine UIKit fixtures with Zig Clang and Darwin LLD."""
import hashlib
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile
import zipfile

from ld64 import ROOT, linker

SOURCE = ROOT / "third_party/ioswine"
BUILD = ROOT / "build"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"

# Pin the app inputs independently of the compiler and linker versions.
UPSTREAM = {
    "SceneLifecycleProbe": {
        "main.m": "fef73b75041ae9418f9ade2c58acb1d3c112a75d0278b7bec89b7de890d01f15",
        "SceneAPI.h": "222db8e84a21ed9693c8f8a52c55256a70c2ef6d9a22d3a7e0f43d0ac14147f5",
        "Info.plist": "b4cd1a7b139ee7ece42268cf8a09a00ed13484e984f715e2bcd05ace922b27c2",
        "Foundation.tbd": "b0f2ccf4ecbb7b9b4f8ecda61e3a3bb0632cf767ead25f1c292f57d5a5714970",
    },
    "TapLamp": {
        "main.m": "46667022d03bf397fb3bf2da3470bcea9bc620ade6a6d1c022169439234867e8",
        "UIKitAPI.h": "2b7c965368b4fce4ced9a6e66f26290f6d72b0e08a4548c872622c92d68bde4d",
        "Info.plist": "73038de7641c07405cb3dfe7e75b7d9bd0f928a96cbb50b1b4681964b082a9ae",
        "UIKit.tbd": "bc126fb9adba74c776dfe05c6872efc194195b8f7de621ff1370241f5f291ed8",
        "libobjc.tbd": "cdbe81caa0a4e4a0816438234a3623983746918b49b503d06afc869ef4af6122",
        "CoreFoundation.tbd": "36b58138e28e99b140825409aa5a4bfdb1a2a03f33c1ae0df6c40ed9c178c53e",
        "libSystem.tbd": "7e453e22668953703ec656e4c34a0a0073ea5bf3c5d398670c3a4402f91fb964",
    },
    "DialogProbe": {
        "main.m": "779ad4117f2d9abb5d1fc9b56bdcf4719f31204bbdd386b2c447519f64d23dea",
        "Info.plist": "de2482bdecbc6417b9dd56889c8258843a24bc7444ca3c95809e2a6f62effcbd",
    },
    "ModalProbe": {
        "main.m": "5faad55fef70b87c5a1cbef6bfc6434c7fc3de586ee7021876c87d351ae62d4b",
        "Info.plist": "cabd3081e1c18cbb902fe14020663bf3cbdfe8d2be0d5db84050968e971b944b",
    },
    "ControlProbe": {
        "main.m": "cf682c37f537ac6524419238d4a8199d99b30deba53323eb1e9b2aa917e76c48",
        "Info.plist": "13a53fe0742dedf8d77062959e8db2cd09dc9a9ea1ecd94d1786956981c30e02",
        "UIKit.tbd": "5601feabb0b5c70c20b44c18a3670eebcb7d70db23b853909c0e3cb42898db42",
        "libobjc.tbd": "8d34fae7d688491e762b8804a22cf198acc1a72ddbd7f6f93a0cc064fcc780b4",
    },
    "EditProbe": {
        "main.m": "6082029f65451a73d77c4b6a07cd3871201998502fc0dd673228a98c2a2cf29f",
        "EditAPI.h": "46c2270b5640841d0e880eb95d84f8b527cddb10639cd63954ebc25e77e03ff0",
        "Info.plist": "8c27998aac24eaff41cec7f7cccbd68b4c17ae39810d7210538352b8baff629c",
        "UIKit.tbd": "33da6c9466526369b0957b2265c3be915149cc300a36c33fa0fbd7c9a4c55f50",
        "Foundation.tbd": "8c45ab0c44c918ce20c2fe0fac8df19611055d61973f0a28b1537390fc821455",
    },
    "DocumentPickerProbe": {
        "main.m": "8e2305732a3d2d11205f2d10323fc7922a70b03c2216de503dfb5c1d1bb431ce",
        "Info.plist": "efb26147c9276fc61111f9ca20fda26f31f0201dd93e774c3eace3653df8f848",
        "UIKit.tbd": "9fd0d73f39216e472e85452b1b81ae1da7705c0ebc4d54184020e5bb61dd74cd",
        "UniformTypeIdentifiers.tbd": "613ff78f65f92396876bd9f7d29914412ad536d09b9635a28b00c7077098e4e6",
    },
    "PhotoPickerProbe": {
        "main.m": "13c2f0a5dff32766d18d09106382be2b779e24eda89d408fbed5e4bf95121616",
        "Info.plist": "c33df251c959e01f9b2d9059e5ee3a8c7b906b85e454110f65508b24eafba4a6",
        "pixel.inc": "006156f89c123a1cd0c6395dd90e41d9ff10e368d492b2fb03ba8b35f5adad56",
        "UIKit.tbd": "7cb98e06888dfbb2245b7e09f96e615578715bedc17a9f0057a92c5f6112e5fe",
        "PhotosUI.tbd": "07e467706111d222278bf496462a700d78e2eadf0473cf483c63e9c6044f9f2c",
    },
}


def check_image(image, frameworks):
    magic, cpu, subtype, kind, count = struct.unpack_from("<5I", image)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 2):
        raise ValueError("expected an ARM64 Mach-O executable")
    if b"iuwp" in image.lower() or b"_ioswine_" in image:
        raise ValueError("executable references a host bridge")
    libraries = set()
    offset = 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<II", image, offset)
        if size < 8 or offset + size > len(image):
            raise ValueError("invalid Mach-O load command")
        if cmd == 0xc:  # LC_LOAD_DYLIB
            start = offset + struct.unpack_from("<I", image, offset + 8)[0]
            libraries.add(image[start:image.index(b"\0", start, offset + size)].decode())
        offset += size
    expected = {"/System/Library/Frameworks/UIKit.framework/UIKit",
                "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                "/usr/lib/libobjc.A.dylib", "/usr/lib/libSystem.B.dylib"}
    for stub in frameworks:
        expected.add(f"/System/Library/Frameworks/{stub.stem}.framework/{stub.stem}")
    if libraries != expected:
        raise ValueError(f"unexpected linked libraries {sorted(libraries)}")


def build_app(source):
    shared = SOURCE / "TapLamp"
    inputs = UPSTREAM[source.name]
    frameworks = []
    if "Foundation.tbd" in inputs:
        frameworks.append(source / "Foundation.tbd")
    for stub in ("UniformTypeIdentifiers.tbd", "PhotosUI.tbd"):
        if stub in inputs:
            frameworks.append(source / stub)
    if source.name in ("DocumentPickerProbe", "PhotoPickerProbe"):
        frameworks.append(SOURCE / "EditProbe/Foundation.tbd")
    uikit = (source if "UIKit.tbd" in inputs else shared) / "UIKit.tbd"
    objc = (source if "libobjc.tbd" in inputs else shared) / "libobjc.tbd"
    info = (source / "Info.plist").read_bytes()
    name = plistlib.loads(info)["CFBundleExecutable"]
    output = BUILD / f"{name}.ipa"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        obj = Path(tmp) / f"{name}.o"
        exe = Path(tmp) / name
        subprocess.run([ZIG, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-nostdlib",
                        "-fno-stack-protector", "-fblocks", "-O2", "-fobjc-arc", "-I", shared, "-c",
                        "main.m", "-o", obj], cwd=source, check=True)
        subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, obj, uikit, *frameworks, objc,
                        shared / "CoreFoundation.tbd", shared / "libSystem.tbd"], cwd=source, check=True)
        image = exe.read_bytes()
        check_image(image, frameworks)
        ipa = Path(tmp) / output.name
        with zipfile.ZipFile(ipa, "w") as archive:
            for filename, data, mode in ((name, image, 0o100755), ("Info.plist", info, 0o100644)):
                member = zipfile.ZipInfo(f"Payload/{name}.app/{filename}")
                member.create_system = 3
                member.external_attr = mode << 16
                archive.writestr(member, data, compress_type=zipfile.ZIP_DEFLATED)
        ipa.replace(output)
    print(f"Built {output}")


def build():
    for app, files in UPSTREAM.items():
        for name, digest in files.items():
            if hashlib.sha256((SOURCE / app / name).read_bytes()).hexdigest() != digest:
                raise ValueError(f"{app}/{name} differs from the upstream fixture")
    BUILD.mkdir(exist_ok=True)
    for app in UPSTREAM:
        build_app(SOURCE / app)


if __name__ == "__main__":
    try:
        build()
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        raise SystemExit(f"ioswine fixture build failed: {error}") from error
