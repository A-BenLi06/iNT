"""Local Aidoku catalog and its dynamically compiled, loopback-only WebAssembly source."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import struct
import threading
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED
import zlib

from .build import HERE, compile_source

HOST = "127.0.0.1"
NAME = "en.iuwp-v1"
META = dict(id="en.iuwp", name="iUWP Books", version=1, languages=["en"], contentRating=0, minAppVersion="0.9")
PAGE_COLORS = ((22, 147, 124), (224, 91, 39))


def png(w, h, color, number):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    # Distinct calibration colors with one or two white bars.
    rgb = bytes(color)
    bar = rgb * (w // 4) + b"\xff\xff\xff" * (w // 2) + rgb * (w // 4)
    rows = (bar if h * 3 // 8 <= y < h * 7 // 16 or (number == 2 and h * 9 // 16 <= y < h * 5 // 8)
            else rgb * w for y in range(h))
    data = b"".join(b"\x00" + row for row in rows)
    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b"")


def encode(obj):
    return json.dumps(obj, separators=(",", ":")).encode()


def resources(port, wasm):
    # Mirror aidoku-cli's commands/package.rs and commands/build.rs. Include
    # only the files served to the guest, never a host directory or private data.
    origin = f"http://{HOST}:{port}"
    icon = png(128, 128, (42, 77, 190), 2)
    metadata = encode(dict(info=dict(META, url=origin), listings=[dict(id="books", name="Books")]))
    package = io.BytesIO()
    with ZipFile(package, "w") as archive:
        for name, body in (("source.json", metadata), ("icon.png", icon), ("main.wasm", wasm),
                           ("LICENSE", (HERE / "LICENSE").read_bytes())):
            archive.writestr(ZipInfo("Payload/" + name), body, compress_type=ZIP_DEFLATED)
    mount = f"sources/{NAME}.aix"
    image = f"icons/{NAME}.png"
    index = encode(dict(name="iUWP", sources=[dict(META, baseURL=origin, iconURL=image, downloadURL=mount)]))
    return {
        "/": index,
        "/index.min.json": index,
        "/index.json": index,
        "/" + mount: package.getvalue(),
        "/" + image: icon,
        "/catalog": b"Field Notes",
        "/details": b"Pages delivered over loopback.\nTest chapter",
        "/pages": b"1.png\n2.png",
        "/cover.png": png(320, 480, (42, 77, 190), 2),
        "/1.png": png(780, 1200, PAGE_COLORS[0], 1),
        "/2.png": png(780, 1200, PAGE_COLORS[1], 2),
    }


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.reply(True)

    def do_HEAD(self):
        self.reply(False)

    def reply(self, send):
        path = self.path.partition("?")[0]
        body = self.server.files.get(path)
        if body is None:
            return self.send_error(404)
        if send:
            self.server.events.append(path)
        if path == "/" or path.endswith(".json"):
            mime = "application/json"
        elif path.endswith(".aix"):
            mime = "application/octet-stream"
        elif path.endswith(".png"):
            mime = "image/png"
        else:
            mime = "text/plain"
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if send:
            self.wfile.write(body)

    def log_message(self, fmt, *args):
        if self.server.verbose:
            super().log_message(fmt, *args)


@contextmanager
def serve(port=0, *, verbose=False):
    """Reserve the loopback port before compiling so the guest's origin cannot race another bind."""
    with ThreadingHTTPServer((HOST, port), Handler) as server:
        port = server.server_port
        server.url = f"http://{HOST}:{port}/index.min.json"
        server.events = []
        server.verbose = verbose
        server.files = resources(port, compile_source(port))
        worker = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05})
        worker.start()
        try:
            yield server
        finally:
            server.shutdown()
            worker.join()
