"""End-to-end hybrid smoke with the compiled Noqeri example, not a mock."""
import http.client
import os
from pathlib import Path
import subprocess
import tempfile
import time
import sys

ROOT=Path(__file__).resolve().parents[1]
def get(port,path,method="GET",headers=None):
    c=http.client.HTTPConnection("127.0.0.1",port,timeout=5)
    try:
        c.request(method,path,headers=headers or {})
        r=c.getresponse()
        return r.status,r.getheader("Content-Type"),r.read()
    finally:
        c.close()

def ready(port,path):
    for _ in range(100):
        try:
            if get(port,path)[0]==200:return
        except OSError:pass
        time.sleep(.05)
    raise RuntimeError("server not ready: "+str(port))

origin=subprocess.Popen([str(ROOT/"build/hybrid")])
try:
    ready(8080,"/")
    with tempfile.TemporaryDirectory() as tmp:
        out=Path(tmp)/"site"
        manifest=ROOT/"examples/routes.tern"
        subprocess.run([sys.executable,str(ROOT/"tools/ssg.py"),"--origin-port","8080","--routes",str(manifest),"--out",str(out)],check=True)
        edge=subprocess.Popen([str(ROOT/"build/native/tern-native"),"8081","8080",str(manifest),str(out)])
        try:
            ready(8081,"/")
            assert b"Hybrid renderer" in get(8081,"/")[2]
            assert b"Static about page" in get(8081,"/about")[2]
            assert b"Revalidated news" in get(8081,"/news")[2]
            status,media,body=get(8081,"/_fragments/news")
            assert status==200 and media.startswith("text/vnd.tern.fragment+html")
            assert b"data-tern-outlet" in body and b"<!doctype" not in body
            status,media,body=get(8081,"/report")
            assert status==200 and b"<h1>Report</h1>" in body and b"Deferred report content" in body
        finally:
            edge.terminate();edge.wait(timeout=15)
finally:
    origin.terminate();origin.wait(timeout=10)
