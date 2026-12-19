"""Build SDK-free Foundation probes from pinned local ioswine Git objects."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
REVISION = "6abc931e37d9c687ef03eb7d73f2ecf081ef236a"


def build(repo, output, name, *, adapt_source=None, foundation=None, core_foundation=None, local_stubs=()):
    """Build from local Git objects, optionally adapting only the temporary main.m."""
    app = output / (name + ".app")
    app.mkdir(parents=True, exist_ok=True)
    exe = app / name
    with tempfile.TemporaryDirectory(prefix="iuwp-ioswine-src-") as folder:
        work = Path(folder)
        stubs = (foundation or f"apps/{name}/Foundation.tbd", "apps/TapLamp/libobjc.tbd",
                 core_foundation or "apps/TapLamp/CoreFoundation.tbd", "libsys/libSystem.tbd")
        for path in (f"apps/{name}/main.m", f"apps/{name}/Info.plist",
                     "apps/NetProbe/FixtureAPI.h", *stubs):
            data = subprocess.check_output(["git", "-C", repo, "--no-lazy-fetch", "show",
                                            f"{REVISION}:tests/{path}"])
            dest = work / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)

        source = work / "apps" / name
        if adapt_source:
            main = source / "main.m"
            main.write_text(adapt_source(main.read_text(encoding="utf-8")), encoding="utf-8")
        extra = []
        if name == "NamedListenerProbe":
            # This revision declares NSDate twice. Import the shared header
            # once under a private name. main.m still uses the system NSDate.
            (source / "prefix.h").write_text('#define NSDate NetProbeDateDeclaration\n'
                                             '#import "../NetProbe/FixtureAPI.h"\n'
                                             '#undef NSDate\n', encoding="ascii")
            extra = ["-include", "prefix.h"]
        zig = ROOT / ".venv/Lib/site-packages/ziglang"
        subprocess.run([zig / "zig.exe", "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding",
                        "-nostdlib", "-fno-stack-protector", "-fblocks", "-O2", "-isystem", zig / "lib/include",
                        "-fobjc-arc", *extra, "-c", "main.m", "-o", "probe.o"],
                       cwd=source, check=True)
        # Require the preinstalled linker even for a partial clone.
        lld = shutil.which("ld64.lld")
        link = [lld] if lld else [ROOT / ".cache/rust-lld.exe", "-flavor", "darwin"]
        subprocess.run([*link, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                        "-fixup_chains", "-e", "_main", "-o", exe, "probe.o",
                        *(work / path for path in stubs), *local_stubs], cwd=source, check=True)
        shutil.copyfile(source / "Info.plist", app / "Info.plist")
    return exe
