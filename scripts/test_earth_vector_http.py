"""Loopback server for test_earth_vector_tiles: the committed OpenFreeMap fixture tile only; no public service."""
import collections
import http.server
import os
import re
import subprocess
import sys
import tempfile
import threading

FIXTURE_TILE = "/14/8667/5389.pbf"
requests = collections.Counter()
fixture = open(sys.argv[2], "rb").read()


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        requests[self.path] += 1
        m = re.fullmatch(r"/14/(\d+)/(\d+)\.pbf", self.path)
        if self.path == FIXTURE_TILE:
            code, body = 200, fixture
        elif m and int(m.group(2)) >= 8192:
            code, body = 503, b""
        else:
            code, body = 404, b""
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix="op-earth-vector-") as cache:
        env = dict(os.environ, POSEIDON_EARTH_VECTOR_URL=f"http://127.0.0.1:{server.server_port}/{{z}}/{{x}}/{{y}}.pbf")
        subprocess.run([sys.argv[1], sys.argv[2], f"http://127.0.0.1:{server.server_port}", cache],
                       check=True, timeout=60, env=env)
    assert requests[FIXTURE_TILE] == 1, requests  # cached for ever after the first transfer
    outage = sum(n for p, n in requests.items() if re.fullmatch(r"/14/\d+/(\d+)\.pbf", p) and int(p.split("/")[3].split(".")[0]) >= 8192)
    assert outage in (3, 6), requests  # three tries a tile, and none again within the minute
    print("Loopback vector tile request-budget checks PASS")
finally:
    server.shutdown()
    server.server_close()
