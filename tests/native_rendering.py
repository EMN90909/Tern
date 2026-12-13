"""Native gateway integration and measured latency; requires native/build.sh."""
import concurrent.futures
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
hits = {}
origin_connections = {}
lock = threading.Lock()
token = "local-test-token-" + "x" * 32

class Origin(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def do_GET(self):
        with lock:
            hits[self.path] = hits.get(self.path, 0) + 1
            seq = hits[self.path]
            origin_connections.setdefault(self.path, set()).add(self.client_address[1])
        if self.path in ("/news", "/tail"):
            time.sleep(.65)
        kind = "text/vnd.tern.fragment+html" if self.path.startswith("/fragment") else "text/html"
        if self.path == "/shell":
            body = b"<!doctype html><html><body><h1>shell</h1>"
        elif self.path == "/tail":
            body = b"<p>deferred</p></body></html>"
        else:
            body = f"<p>{self.path}:{seq}</p>".encode()
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Cache-Control", "private, no-store" if self.path == "/private" else "public, max-age=1, stale-while-revalidate=8")
        if self.path == "/cookie":
            self.send_header("Set-Cookie", "session=secret")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]

def request(port, path, method="GET", headers=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=8)
    try:
        conn.request(method, path, headers=headers or {})
        res = conn.getresponse()
        return res.status, res.getheader("X-Tern-Cache"), res.read(), res.getheader("Content-Type")
    finally:
        conn.close()

def p95(values):
    return sorted(values)[int(.95 * (len(values)-1))]

server = ThreadingHTTPServer(("127.0.0.1", 0), Origin)
threading.Thread(target=server.serve_forever, daemon=True).start()
up = server.server_port
edge = port()
try:
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        manifest = tmp / "routes.tern"
        manifest.write_text("""ssr html /dynamic /dynamic - 0 0
ssg html /static /static - 0 0
isr html /news /news - 1 8
isr fragment /fragment /fragment - 1 8
stream html /stream /shell /tail 0 0
isr html /private /private - 1 8
isr html /cookie /cookie - 1 8
""")
        bad = tmp / "bad.tern"
        bad.write_text("ssg html /private /private - 0 0\n")
        command = [sys.executable, str(ROOT/"tools/ssg.py"), "--origin-port", str(up), "--routes"]
        assert subprocess.run(command+[str(bad),"--out",str(tmp/"bad")],capture_output=True).returncode != 0
        assert not (tmp/"bad").exists()
        subprocess.run(command+[str(manifest),"--out",str(tmp/"static")],check=True)
        process = subprocess.Popen([os.environ.get("TERN_NATIVE_BINARY",str(ROOT/"build/native/tern-native")),str(edge),str(up),str(manifest),str(tmp/"static")],
                                   env={**os.environ,"TERN_INVALIDATION_TOKEN":token})
        try:
            for _ in range(100):
                try:
                    assert request(edge,"/static")[0] == 200
                    break
                except OSError:
                    time.sleep(.03)
            else:
                raise RuntimeError("gateway failed to start")
            assert request(edge,"/static")[2] == b"<p>/static:1</p>"
            assert hits["/static"] == 1
            assert request(edge,"/dynamic")[2] != request(edge,"/dynamic")[2]
            assert len(origin_connections["/dynamic"]) == 1, origin_connections["/dynamic"]
            if os.environ.get("TERN_NATIVE_BINARY"):
                # A slow origin must not stall independent static requests.
                with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                    slow=pool.submit(request,edge,"/stream")
                    time.sleep(.08)
                    start=time.monotonic()
                    assert request(edge,"/static")[0]==200
                    assert time.monotonic()-start<.4
                    assert slow.result()[0]==200
            assert request(edge,"/private")[0] == 503
            assert request(edge,"/cookie")[0] == 503
            assert request(edge,"/news",headers={"Cookie":"a=b"})[0] == 403
            assert request(edge,"/news?x=1")[0] == 400
            assert request(edge,"/news")[2] == b"<p>/news:1</p>"
            assert request(edge,"/news")[2] == b"<p>/news:1</p>"
            assert hits["/news"] == 1
            time.sleep(1.1)
            t = time.monotonic()
            assert request(edge,"/news")[1:3] == ("STALE",b"<p>/news:1</p>")
            stale_ms = (time.monotonic()-t)*1000
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                assert all(x[0] == 200 for x in pool.map(lambda _:request(edge,"/news"),range(4)))
            assert hits["/news"] == 2
            time.sleep(.75)
            assert request(edge,"/news")[2] == b"<p>/news:2</p>"
            assert request(edge,"/__tern/invalidate","POST",{"X-Tern-Route":"/news"})[0] == 403
            assert request(edge,"/__tern/invalidate","POST",{"X-Tern-Route":"/news","X-Tern-Token":token})[0] == 200
            assert request(edge,"/news")[2] == b"<p>/news:3</p>"
            assert request(edge,"/fragment")[3].startswith("text/vnd.tern.fragment+html")
            conn = http.client.HTTPConnection("127.0.0.1",edge,timeout=8)
            t = time.monotonic()
            conn.request("GET","/stream")
            res = conn.getresponse()
            first = res.read(len(b"<!doctype html><html><body><h1>shell</h1>"))
            first_ms = (time.monotonic()-t)*1000
            assert first.endswith(b"shell</h1>")
            assert res.read() == b"<p>deferred</p></body></html>"
            total_ms = (time.monotonic()-t)*1000
            conn.close()
            assert total_ms-first_ms > 400, (first_ms,total_ms)
            values = []
            for _ in range(100):
                t = time.monotonic()
                assert request(edge,"/static")[0] == 200
                values.append((time.monotonic()-t)*1000)
            print(json.dumps({"static_p50_ms":statistics.median(values),"static_p95_ms":p95(values),
                              "isr_stale_ms":stale_ms,"stream_first_shell_ms":first_ms,"stream_total_ms":total_ms}))
        finally:
            process.terminate()
            process.wait(timeout=15)
finally:
    server.shutdown()
