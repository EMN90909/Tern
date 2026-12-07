#!/usr/bin/env python3
"""Build-time public SSG from the same Noqeri origin used by SSR."""
import argparse
import http.client
import os
from pathlib import Path
import re
import shutil
import tempfile

LIMIT = 1024 * 1024

def path_ok(p):
    return (len(p) < 512 and re.fullmatch(r"/[A-Za-z0-9/_.-]*", p)
            and ".." not in p and "//" not in p and "." not in p.split("/")
            and (p == "/" or not p.endswith("/")))

def routes(file):
    seen = set()
    for line in file.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        mode, kind, path, source, tail, ttl, stale = line.split()
        if (mode not in ("ssr", "ssg", "isr", "stream") or kind not in ("html", "fragment")
                or not path_ok(path) or not path_ok(source) or path in seen
                or path == "/__tern/invalidate" or len(seen) >= 64):
            raise ValueError("invalid or duplicate route: " + path)
        seen.add(path)
        if mode == "ssg":
            if tail != "-" or ttl != "0" or stale != "0":
                raise ValueError("invalid SSG declaration")
            yield kind, path, source

def fetch(port, source, kind):
    media = "text/html" if kind == "html" else "text/vnd.tern.fragment+html"
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        conn.request("GET", source, headers={"Accept": media})
        res = conn.getresponse()
        cc = ",".join(v for k, v in res.getheaders() if k.lower() == "cache-control")
        directives = {part.strip().lower().split("=", 1)[0].strip() for part in cc.split(",")}
        if (res.status != 200 or res.getheader("Content-Type", "").split(";")[0].strip().lower() != media
                or "public" not in directives or directives & {"private", "no-store", "no-cache", "must-revalidate", "proxy-revalidate", "s-maxage"}
                or any(res.getheader(k) is not None for k in ("Set-Cookie", "Vary", "Content-Encoding", "Age", "Content-Range"))):
            raise ValueError("origin did not explicitly return public HTML: " + source)
        body = res.read(LIMIT + 1)
        if not body or len(body) > LIMIT:
            raise ValueError("invalid SSG response size: " + source)
        body.decode("utf-8")
        return body
    finally:
        conn.close()

def build(port, manifest, output):
    output = output.absolute()
    if output.exists() or output.is_symlink():
        raise ValueError("use a new output directory for each build")
    output.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=".tern-ssg-", dir=output.parent))
    try:
        count = 0
        for kind, route, source in routes(manifest):
            target = stage / route.lstrip("/") / "index.html"
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(fetch(port, source, kind))
            count += 1
        if not count:
            raise ValueError("no SSG routes")
        os.rename(stage, output)
        print(f"SSG: generated {count} routes in {output}")
    finally:
        if stage.exists():
            shutil.rmtree(stage)

if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--origin-port", type=int, required=True)
    p.add_argument("--routes", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    args = p.parse_args()
    if not 0 < args.origin_port < 65536:
        p.error("invalid port")
    build(args.origin_port, args.routes, args.out)
