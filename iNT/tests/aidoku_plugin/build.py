"""Build the local WebAssembly source without writing into an installed Rust toolchain."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
CACHE = HERE.parents[1] / ".cache"
BUILD = CACHE / "aidoku-plugin/repro"
TARGET = "wasm32-unknown-unknown"
RUST_STD = f"https://static.rust-lang.org/dist/rust-std-1.90.0-{TARGET}.tar.xz"
RUST_STD_SHA = "e6e3964f4a9639688577d5a3609633b983c795ad8de43c9eceb878a84d1aeb78"


def fetch_std(dest):
    # Fallback for the isolated Rust 1.90.0 compiler used by tools/wsm.
    with tempfile.TemporaryDirectory(dir=BUILD) as folder:
        archive = Path(folder) / "rust-std.tar.xz"
        with urllib.request.urlopen(RUST_STD, timeout=90) as source, archive.open("wb") as out:
            shutil.copyfileobj(source, out)
        with archive.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != RUST_STD_SHA:
                raise ValueError("unexpected Rust 1.90.0 wasm32 standard library digest")
        with tarfile.open(archive) as tar:
            tar.extractall(folder, filter="data")
        (Path(folder) / f"rust-std-1.90.0-{TARGET}/rust-std-{TARGET}").rename(dest)


def compile_source(port, *, prepare=False):
    BUILD.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, CARGO_HOME=str(BUILD / "cargo"), CARGO_TARGET_DIR=str(BUILD / "target"),
               CARGO_NET_GIT_FETCH_WITH_CLI="true", IUWP_BOOKS_PORT=str(port))
    if not shutil.which("cargo"):
        env["PATH"] = str(CACHE / "wsm-probe/toolchain/bin") + os.pathsep + env["PATH"]
    cargo, compiler = (shutil.which(tool, path=env["PATH"]) for tool in ("cargo", "rustc"))
    if not cargo or not compiler:
        raise RuntimeError("install Rust with cargo and the wasm32-unknown-unknown target")

    def rustc(*args):
        return subprocess.check_output([compiler, *args], env=env, text=True).strip()

    lib = Path(rustc("--print", "target-libdir", "--target", TARGET))
    if not any(lib.glob("libcore-*.rlib")):
        std = BUILD / "sysroot"
        if not rustc("--version").startswith("rustc 1.90.0 "):
            raise RuntimeError(f"missing Rust target, run rustup target add {TARGET}")
        if not std.exists():
            if not prepare:
                raise RuntimeError("run tests/aidoku_plugin --prepare to fetch the wasm32 target")
            fetch_std(std)
        env["CARGO_ENCODED_RUSTFLAGS"] = f"--sysroot={std}"
        # rust-lld resides in the compiler's sysroot rather than this target-only sysroot.
        linker = Path(rustc("--print", "target-libdir")).parent / "bin/rust-lld.exe"
        env["CARGO_TARGET_WASM32_UNKNOWN_UNKNOWN_LINKER"] = str(linker)
    args = ["--manifest-path", HERE / "Cargo.toml", "--target", TARGET, "--locked"]
    if not prepare:
        args.append("--offline")
    subprocess.run([cargo, "build", "--release", *args],
                   env=env, check=True, timeout=300)
    wasm = (BUILD / "target" / TARGET / "release/iuwp_books.wasm").read_bytes()
    if f"http://127.0.0.1:{port}".encode() not in wasm:
        raise ValueError("compiled WebAssembly does not contain the selected loopback origin")
    return wasm
