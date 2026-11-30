#!/usr/bin/env python3
"""Tiny host-side file server for the QEMU guest (QEMU user networking reaches
the host as 10.0.2.2). Binds to 127.0.0.1 only.

  qemu/fileserve.py <dir> [port]      GET  http://10.0.2.2:8000/<file>  -> <dir>/<file>
                                      PUT  http://10.0.2.2:8000/upload/<name> -> <dir>/upload/<name>
"""
import http.server, os, sys

ROOT = os.path.abspath(sys.argv[1])
UP = os.path.join(ROOT, "upload")
os.makedirs(UP, exist_ok=True)


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=ROOT, **k)

    def do_PUT(self):
        name = os.path.basename(self.path)
        n = int(self.headers.get("Content-Length", 0))
        with open(os.path.join(UP, name), "wb") as f:
            f.write(self.rfile.read(n))
        self.send_response(201)
        self.end_headers()

    def log_message(self, *a):
        pass


port = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
