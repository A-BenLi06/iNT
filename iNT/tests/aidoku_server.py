"""Local, account-free Suwayomi HTTP fixture for Aidoku v0.9-4.

Wire shapes follow Aidoku/Aidoku ceee58b (Core/Sources/BuiltIn/Suwayomi).
Only the three supplied PNGs are served.
"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
from threading import Lock, Thread
import time

PAGES = ("/1.png", "/2.png", "/3.png")
MANGA = {"id": 1, "title": "Signal", "thumbnailUrl": "/cover.png", "author": "iUWP"}
CHAPTER = {"id": 11, "mangaId": 1, "chapterNumber": 1, "name": "First"}


class Handler(BaseHTTPRequestHandler):
    timeout = 10

    def log_message(self, *args):
        pass

    def reply(self, status, body, operation=None):
        if self.server.verbose:
            print(status, self.command, self.path, operation or "", flush=True)
        with self.server.lock:
            if status == 200:
                self.server.events.append(operation or self.path)
            else:
                self.server.failures.append((self.command, self.path, operation, status))
        image = isinstance(body, bytes)
        if not image:
            body = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "image/png" if image else "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/":
            self.reply(200, {})
        elif self.path in self.server.images:
            self.reply(200, self.server.images[self.path])
        else:
            self.reply(404, {})

    def do_POST(self):
        if self.path != "/api/graphql":
            self.reply(404, {})
            return
        operation = None
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 65536 or self.headers.get_content_type() != "application/json":
                raise ValueError
            data = json.loads(self.rfile.read(length))
            # Aidoku omits operationName from most of its named queries.
            match = re.match(r"\s*(?:query|mutation)\s+(\w+)\b", data["query"])
            if not match:
                raise ValueError
            operation = match.group(1)
            variables = data.get("variables", {})
            if data.get("operationName", operation) != operation or not isinstance(variables, dict):
                raise ValueError
            result = self.server.graphql(operation, variables)
        except (ValueError, KeyError, TypeError):
            self.reply(400, {"errors": [{"message": "Unexpected request"}]}, operation)
            return
        self.reply(200, {"data": result}, operation)


class Server(ThreadingHTTPServer):
    def __init__(self, pages, port=0, verbose=False):
        self.images = {name: (Path(pages) / name[1:]).read_bytes() for name in PAGES}
        if not all(data.startswith(b"\x89PNG\r\n\x1a\n") for data in self.images.values()):
            raise ValueError("Expected 1.png, 2.png and 3.png")
        self.images["/cover.png"] = self.images[PAGES[0]]
        self.lock = Lock()
        self.events = []
        self.failures = []
        self.verbose = verbose
        super().__init__(("127.0.0.1", port), Handler)
        self.url = f"http://127.0.0.1:{self.server_port}"

    @staticmethod
    def graphql(operation, variables):
        if operation == "AUTH_MODE":
            return {"settings": {"authMode": "NONE"}}
        if operation == "GetCategories":
            return {"categories": {"nodes": []}}
        if operation == "GetMangaTags":
            return {"mangas": {"nodes": [{"genre": ["Demo"]}]}}
        if operation == "SearchManga":
            return {"mangas": {"nodes": [{**MANGA, "chapters": {"totalCount": 1}}]}}
        if operation == "GetMangaUpdate" and variables["mangaId"] == MANGA["id"]:
            return {"manga": {**MANGA, "status": "COMPLETED", "genre": ["Demo"]},
                    "chapters": {"nodes": [CHAPTER]}}
        if operation == "GetPages" and variables["chapterId"] == CHAPTER["id"]:
            return {"fetchChapterPages": {"pages": PAGES}}

        raise ValueError

    def __enter__(self):
        self.worker = Thread(target=self.serve_forever, daemon=True)
        self.worker.start()
        return self

    def __exit__(self, *args):
        self.shutdown()
        self.worker.join()
        self.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=4567)
    parser.add_argument("--pages", type=Path, required=True)
    parser.add_argument("--stop-file", type=Path)
    options = parser.parse_args()
    with Server(options.pages, options.port, verbose=True) as server:
        print(server.url, flush=True)
        try:
            while not options.stop_file or not options.stop_file.exists():
                time.sleep(.25)
        except KeyboardInterrupt:
            pass
