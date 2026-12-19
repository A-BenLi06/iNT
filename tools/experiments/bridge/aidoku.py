"""Compare two modes of the same X3 host with iNT's Windows Settings test."""
import argparse
import json
import os
from pathlib import Path
from statistics import median
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build/arch-bridge"
sys.path.insert(0, str(ROOT / "tests"))
import aidoku_benchmark as bench


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("ipa", type=Path)
    parser.add_argument("--repeat", type=int, default=2)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    tempfile.tempdir = str(OUT)
    bench.args = argparse.Namespace(**vars(args), window_settings=True, direct_composition=False,
                                    reactivate=False, wheel=False, scroll=False, stability_seconds=0,
                                    profile_guest=False, profile_translation=False, profile_dispatch=False)
    reference = None
    runs = []
    for cycle in range(args.repeat):
        for enabled in ((True, False) if cycle % 2 else (False, True)):
            os.environ["INT_EXPERIMENT_X3"] = "1" if enabled else "0"
            print(f"cycle={cycle + 1} bridge={enabled}", flush=True)
            test = bench.Benchmark()
            try:
                first, tap, digest = test.measure(OUT / "x3.exe")
                log = (test.work / "stderr.log").read_text(encoding="utf-8", errors="replace")
            finally:
                test.doCleanups()
            reference = reference or digest
            if reference != digest:
                raise AssertionError("Settings window RGB mismatch")
            counts = [line for line in log.splitlines() if line.startswith("X3 ")]
            if len(counts) != int(enabled):
                raise AssertionError(f"unexpected hook summaries: {counts}")
            counters = {}
            if enabled:
                print(counts[0], flush=True)
                counters = {k: int(v) for k, v in (s.split("=") for s in counts[0].split()[1:])}
                if not counters["copied"]:
                    raise AssertionError("no memmove calls bridged")
            runs.append(dict(enabled=enabled, first_s=first, release_to_submit_s=tap,
                             settings_rgb=digest, counters=counters))
    for key in ("first_s", "release_to_submit_s"):
        off, on = (median(row[key] for row in runs if row["enabled"] == state)
                   for state in (False, True))
        print(f"{key} off={off:.3f} on={on:.3f} elapsed_change={on / off - 1:+.2%}")
    (OUT / "results.json").write_text(json.dumps(runs, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
