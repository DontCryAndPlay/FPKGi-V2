# Range-capable HTTP server for tests/dltest: serves one file; requests whose range starts in the
# "slow" pieces trickle, so the downloader has to split them (head-of-line rescue).
import http.server, os, sys, threading, time

PATH, PORT, SLOW_EVERY = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
DATA = open(PATH, "rb").read()
PIECE = 1024 * 1024
count = {"n": 0}
lock = threading.Lock()

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send_range(self, head):
        rng = self.headers.get("Range")
        start, end = 0, len(DATA) - 1
        if rng:
            a, b = rng.split("=")[1].split("-")
            start = int(a); end = int(b) if b else len(DATA) - 1
        body = DATA[start:end + 1]
        self.send_response(206 if rng else 200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Accept-Ranges", "bytes")
        if rng:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, len(DATA)))
        self.end_headers()
        if head:
            return
        with lock:
            count["n"] += 1
            n = count["n"]
        # Original piece requests (start on a piece boundary) for every SLOW_EVERY-th one trickle.
        slow = rng and start % PIECE == 0 and (start // PIECE) % SLOW_EVERY == 1
        step = 16 * 1024
        for i in range(0, len(body), step):
            try:
                self.wfile.write(body[i:i + step])
            except Exception:
                return
            if slow:
                time.sleep(0.05)
    def do_GET(self): self.send_range(False)
    def do_HEAD(self): self.send_range(True)

http.server.ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
