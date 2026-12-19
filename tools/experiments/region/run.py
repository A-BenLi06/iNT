"""Run the bounded X1/X2 experiment on a locally provisioned 24C69 cache."""

import argparse
import hashlib
import json
import platform
import statistics
import subprocess
import tempfile
from datetime import datetime
from pathlib import Path
from time import perf_counter

from translate import BLOCKS, CODE_HASH, read_blocks, translate

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
OUT = ROOT / "build/arch-region"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
UNICORN = ROOT / "build/x64/unicorn.a"
TARGET = ["cc", "-target", "x86_64-windows-gnu"]
FLAGS = [*TARGET, "-O3", "-shared", "-nostdlib", "-s"]
SUBCACHE = "System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e.01"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def milliseconds(start):
    return round((perf_counter() - start) * 1000, 4)


def run_probe(*command):
    process = subprocess.run(command, check=True, timeout=60, stdout=subprocess.PIPE, text=True)
    return json.loads(process.stdout)


class CacheMiss(Exception):
    pass


def launch(probe, dll, identity, trusted, *args):
    # A newly built artifact and its identity/digest live in the parent for
    # one invocation only. Never take a digest from a previous run's report.
    if trusted != (identity, digest(dll.read_bytes())):
        raise CacheMiss
    return run_probe(probe, dll, *args)


def cache_key(uuid, code, version):
    info = [uuid, digest(code), BLOCKS, FLAGS, version,
            digest((HERE / "state.h").read_bytes()), digest((HERE / "translate.py").read_bytes())]
    return digest(json.dumps(info).encode())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sysroot", type=Path, default=ROOT / ".cache/sysroot")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=OUT))
    probe = work / "probe.exe"
    source, dll, guest = work / "loop.c", work / "loop.dll", work / "guest.bin"
    subcache = args.sysroot / SUBCACHE
    version = subprocess.check_output([ZIG, "version"], text=True).strip()

    # Compiling the test harness is not part of translation or cache startup.
    setup = perf_counter()
    subprocess.run([ZIG, *TARGET, "-O2", "-Wall", "-Wextra", "-municode",
                    "-Ibuild/x64/include", HERE / "probe.c", UNICORN, "-lwinmm", "-o", probe],
                   cwd=ROOT, check=True)
    setup_ms = milliseconds(setup)

    start = perf_counter()
    uuid, code = read_blocks(subcache)
    key = cache_key(uuid, code, version)
    source.write_text(translate(code), encoding="ascii")
    prepared_ms = milliseconds(start)
    compile_start = perf_counter()
    subprocess.run([ZIG, *FLAGS, "-I", HERE, source, "-o", dll], cwd=work, check=True)
    compile_ms = milliseconds(compile_start)
    trusted = key, digest(dll.read_bytes())
    cold = launch(probe, dll, key, trusted)
    cold["wall_ms"] = milliseconds(start)
    guest.write_bytes(code)
    warm, jit = [], []
    for i in range(8):
        for cached in (i % 2 == 0, i % 2 != 0):
            start = perf_counter()
            cache_id = cache_key(*read_blocks(subcache), version)
            if cached:
                check = launch(probe, dll, cache_id, trusted)
            else:
                check = run_probe(probe, "--jit", guest)
            check["wall_ms"] = milliseconds(start)
            (warm if cached else jit).append(check)

    result = launch(probe, dll, key, trusted, guest)
    medians = []
    for depth in sorted({t["depth"] for t in result["timings"]}):
        rows = [t for t in result["timings"] if t["depth"] == depth]
        summary = {name: round(statistics.median(t[name] for t in rows), 4)
                   for name in ("separate_ns", "region_ns", "unicorn_loop_ns")}
        summary["depth"] = depth
        summary["separate_over_region"] = round(summary["separate_ns"] / summary["region_ns"], 3)
        medians.append(summary)

    broken = work / "bad.dll"
    broken.write_bytes(dll.read_bytes()[:-1])
    for candidate, identity in [(dll, cache_key(uuid, code[:-1], version)), (broken, key)]:
        try:
            launch(probe, candidate, identity, trusted)
        except CacheMiss:
            continue
        raise RuntimeError("cache accepted a mismatched input or truncated DLL")

    report = {
        "timestamp": datetime.now().astimezone().isoformat(),
        "work": str(work.relative_to(ROOT)), "host": platform.platform(), "zig": version,
        "guest_code_sha256": CODE_HASH, "subcache_uuid": uuid,
        "unicorn_sha256": digest(UNICORN.read_bytes()),
        "cache_key": key, "dll_sha256": trusted[1], "dll_bytes": dll.stat().st_size,
        "rejected_mismatches": 2, "harness_build_ms": setup_ms,
        "prepare_ms": prepared_ms, "compile_ms": compile_ms,
        "cold": cold, "warm": warm, "jit": jit,
        "warm_median_ms": round(statistics.median(run["wall_ms"] for run in warm), 4),
        "jit_median_ms": round(statistics.median(run["wall_ms"] for run in jit), 4),
        "warm_load_median_us": round(statistics.median(run["load_and_lookup_us"] for run in warm), 3),
        "jit_emu_median_us": round(statistics.median(run["emu_start_us"] for run in jit), 3),
        "medians": medians, **result,
    }
    output = json.dumps(report, indent=2)
    (work / "verification.json").write_text(output + "\n", encoding="utf-8")
    (OUT / "verification.json").write_text(output + "\n", encoding="utf-8")
    print(output)


if __name__ == "__main__":
    main()
