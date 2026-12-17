"""Run this directory as a script, including on Windows without an installed package."""
import argparse
from pathlib import Path
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from aidoku_plugin import serve
from aidoku_plugin.build import compile_source


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Aidoku loopback catalog")
    parser.add_argument("--prepare", action="store_true", help="download locked build dependencies and exit")
    parser.add_argument("--port", type=int, default=0, help="local port, defaults to an ephemeral port")
    args = parser.parse_args()
    if not 0 <= args.port <= 65535:
        parser.error("port out of range")
    if args.prepare:
        compile_source(args.port or 4568, prepare=True)
    else:
        with serve(args.port, verbose=True) as server:
            print(server.url, flush=True)
            try:
                threading.Event().wait()
            except KeyboardInterrupt:
                pass
