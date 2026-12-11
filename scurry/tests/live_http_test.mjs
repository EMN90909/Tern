// SPDX-License-Identifier: MIT
import fs from "node:fs";
import path from "node:path";
import net from "node:net";
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";

const ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..");
const NOQERI = process.env.NOQERI || "/home/antigravity/EMN90909/Noqeri/build/noqeri";
const TMP = fs.mkdtempSync("/tmp/scurry-live-");

function readProcRssKb(pid) {
  try {
    const s = fs.readFileSync(`/proc/${pid}/status`, "utf8");
    const m = s.match(/VmRSS:\s+(\d+)\s+kB/);
    return m ? Number(m[1]) : 0;
  } catch {
    return 0;
  }
}

function rawHttp(port, rawReq) {
  return new Promise((resolve, reject) => {
    const sock = net.createConnection({ host: "127.0.0.1", port }, () => {
      sock.write(rawReq);
    });
    const chunks = [];
    sock.on("data", (d) => chunks.push(d));
    sock.on("end", () => resolve(Buffer.concat(chunks).toString("utf8")));
    sock.on("error", reject);
  });
}

async function waitPort(port, proc) {
  const t0 = performance.now();
  for (let i = 0; i < 200; i++) {
    try {
      await new Promise((res, rej) => {
        const s = net.createConnection({ host: "127.0.0.1", port }, () => { s.end(); res(); });
        s.on("error", rej);
      });
      return performance.now() - t0;
    } catch {
      if (proc.exitCode !== null) throw new Error(`Server exited early with ${proc.exitCode}`);
      await new Promise((r) => setTimeout(r, 5));
    }
  }
  throw new Error(`Timed out waiting for port ${port}`);
}

// High-concurrency keep-alive pipelined HTTP/1.1 load generator measuring req/s, p50/p99, and peak RSS.
async function benchKeepAlive(port, pid, pathStr, connections = 50, durationMs = 2000) {
  const reqBuf = Buffer.from(`GET ${pathStr} HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n\r\n`);
  const latencies = [];
  let totalOk = 0;
  let peakRssKb = readProcRssKb(pid);
  const stopAt = performance.now() + durationMs;

  const rssTimer = setInterval(() => {
    const k = readProcRssKb(pid);
    if (k > peakRssKb) peakRssKb = k;
  }, 50);

  async function worker() {
    return new Promise((resolve) => {
      const sock = net.createConnection({ host: "127.0.0.1", port });
      sock.setNoDelay(true);
      let buf = "";
      let reqStart = 0;
      const sendNext = () => {
        if (performance.now() >= stopAt) {
          sock.end();
          return;
        }
        reqStart = performance.now();
        sock.write(reqBuf);
      };
      sock.on("connect", sendNext);
      sock.on("data", (chunk) => {
        buf += chunk.toString("latin1");
        for (;;) {
          const hdrEnd = buf.indexOf("\r\n\r\n");
          if (hdrEnd === -1) break;
          const clMatch = buf.slice(0, hdrEnd).match(/Content-Length:\s*(\d+)/i);
          const bodyLen = clMatch ? Number(clMatch[1]) : 0;
          const totalLen = hdrEnd + 4 + bodyLen;
          if (buf.length < totalLen) break;
          buf = buf.slice(totalLen);
          latencies.push(performance.now() - reqStart);
          totalOk++;
          sendNext();
        }
      });
      sock.on("close", resolve);
      sock.on("error", resolve);
    });
  }

  const t0 = performance.now();
  await Promise.all(Array.from({ length: connections }, () => worker()));
  clearInterval(rssTimer);
  const elapsedSec = (performance.now() - t0) / 1000;
  latencies.sort((a, b) => a - b);
  const p50 = latencies.length ? latencies[Math.floor(latencies.length * 0.5)] : 0;
  const p99 = latencies.length ? latencies[Math.floor(latencies.length * 0.99)] : 0;
  return {
    rps: Math.round(totalOk / elapsedSec),
    total_ok: totalOk,
    p50_ms: Number(p50.toFixed(3)),
    p99_ms: Number(p99.toFixed(3)),
    peak_rss_mb: Number((peakRssKb / 1024).toFixed(2)),
  };
}

async function run() {
  // Prepare static dir for serveStatic test
  const pubDir = path.join(TMP, "public");
  fs.mkdirSync(pubDir, { recursive: true });
  fs.writeFileSync(path.join(pubDir, "hello.txt"), "SCURRY_STATIC_ASSET", "utf8");
  fs.writeFileSync(path.join(TMP, "secret.txt"), "OUTSIDE_ROOT", "utf8");

  // Build Server A (functional parity + security middleware) & Server B (multi-worker throughput bench)
  const srcA = path.join(TMP, "srv_func.noqeri");
  const binA = path.join(TMP, "srv_func");
  fs.writeFileSync(srcA, `// SPDX-License-Identifier: MIT
import "${path.join(ROOT, "src", "native_bridge.noqeri")}"
function main(): int {
    let app: usize = native_app_new(1 as u32, 256 as u32, 5000 as u32)
    if app == 0 as usize { return 1 }
    native_use_cors(app, "*")
    native_use_json_guard(app, 256 as u32)
    native_use_request_id(app, true)
    native_use_static(app, "/static", "${pubDir}", true, "public, max-age=120")
    native_use_rate_limit(app, 60000 as u64, 15 as u32)
    native_route(app, "GET", "/", 1 as u32, 200 as i32, "application/json", "{\\"ok\\":true}")
    native_route(app, "GET", "/users/:id", 2 as u32, 200 as i32, "application/json", "{\\"user\\":true}")
    native_route(app, "POST", "/api/echo", 3 as u32, 201 as i32, "application/json", "{\\"created\\":true}")
    let rc: int = native_listen(app, "127.0.0.1", 18091 as u16)
    native_app_free(app)
    return rc
}
let _rc: int = main()
`);
  // Reuse Scurry's project.nqon native config by passing explicit native links
  execFileSync(NOQERI, [
    "build-exe", srcA, binA, "--backend=llvm", "-O3", "--thinlto",
  ], { cwd: ROOT, stdio: "inherit" });

  // Functional tests
  const tStartA = performance.now();
  const procA = spawn(binA, [], { stdio: "ignore" });
  const coldStartMs = await waitPort(18091, procA);
  try {
    const rHome = await rawHttp(18091, "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rHome.includes("200 OK") && rHome.includes("Access-Control-Allow-Origin: *") && rHome.includes("X-Request-Id: sc-"), rHome);

    const rNqon = await rawHttp(18091, "GET / HTTP/1.1\r\nHost: x\r\nAccept: application/nqon\r\nConnection: close\r\n\r\n");
    assert(rNqon.includes("Content-Type: application/nqon"), rNqon);

    const rParam = await rawHttp(18091, "GET /users/42 HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rParam.includes("200 OK") && rParam.includes('{"user":true}'), rParam);

    const rPost = await rawHttp(18091, "POST /api/echo HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: 7\r\nConnection: close\r\n\r\n{\"a\":1}");
    assert(rPost.includes("201 Created"), rPost);

    const rBadJson = await rawHttp(18091, "POST /api/echo HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: 5\r\nConnection: close\r\n\r\n{bad!");
    assert(rBadJson.includes("400 Bad Request"), rBadJson);

    const rTooBig = await rawHttp(18091, "POST /api/echo HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: 512\r\nConnection: close\r\n\r\n");
    assert(rTooBig.includes("413 Payload Too Large"), rTooBig);

    const rCors = await rawHttp(18091, "OPTIONS /api/echo HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rCors.includes("204 No Content"), rCors);

    const rStatic = await rawHttp(18091, "GET /static/hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rStatic.includes("200 OK") && rStatic.includes("SCURRY_STATIC_ASSET"), rStatic);
    const etagMatch = rStatic.match(/ETag:\s*("[^"]+")/);
    assert(etagMatch, "missing ETag");
    const r304 = await rawHttp(18091, `GET /static/hello.txt HTTP/1.1\r\nHost: x\r\nIf-None-Match: ${etagMatch[1]}\r\nConnection: close\r\n\r\n`);
    assert(r304.includes("304 Not Modified"), r304);

    const rTrav = await rawHttp(18091, "GET /static/../secret.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rTrav.includes("403 Forbidden"), rTrav);
    const rTravEnc = await rawHttp(18091, "GET /static/%2e%2e/secret.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(rTravEnc.includes("403 Forbidden"), rTravEnc);

    const r404 = await rawHttp(18091, "GET /nope HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    assert(r404.includes("404 Not Found"), r404);

    // Exhaust rate limit (15 max per window)
    let got429 = false;
    for (let i = 0; i < 10; i++) {
      const rr = await rawHttp(18091, "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
      if (rr.includes("429 Too Many Requests")) { got429 = true; break; }
    }
    assert(got429, "expected 429 rate limit");
  } finally {
    procA.kill("SIGTERM");
    await new Promise((r) => procA.on("close", r));
  }

  // Benchmark setup:
  // 1) Scurry (workers=2, LLVM AOT -O3 --thinlto)
  const srcB = path.join(TMP, "srv_bench.noqeri");
  const binB = path.join(TMP, "srv_bench");
  fs.writeFileSync(srcB, `// SPDX-License-Identifier: MIT
import "${path.join(ROOT, "src", "native_bridge.noqeri")}"
function main(): int {
    let app: usize = native_app_new(2 as u32, 1048576 as u32, 5000 as u32)
    if app == 0 as usize { return 1 }
    native_use_cors(app, "*")
    native_route(app, "GET", "/", 1 as u32, 200 as i32, "application/json", "{\\"ok\\":true}")
    native_route(app, "GET", "/users/:id", 2 as u32, 200 as i32, "application/json", "{\\"id\\":42}")
    let rc: int = native_listen(app, "127.0.0.1", 18092 as u16)
    native_app_free(app)
    return rc
}
let _rc: int = main()
`);
  execFileSync(NOQERI, [
    "build-exe", srcB, binB, "--backend=llvm", "-O3", "--thinlto",
  ], { cwd: ROOT, stdio: "inherit" });

  // 2) Rust native baseline server (rustc -O3 std::net threaded worker keep-alive)
  const rustSrc = path.join(TMP, "rust_srv.rs");
  const rustBin = path.join(TMP, "rust_srv");
  fs.writeFileSync(rustSrc, `
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::thread;

fn handle(mut s: TcpStream) {
    let _ = s.set_nodelay(true);
    let mut buf = [0u8; 4096];
    let resp = b"HTTP/1.1 200 OK\\r\\nContent-Type: application/json\\r\\nContent-Length: 11\\r\\nConnection: keep-alive\\r\\nAccess-Control-Allow-Origin: *\\r\\n\\r\\n{\\"ok\\":true}";
    loop {
        match s.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(_) => {
                if s.write_all(resp).is_err() { break; }
            }
        }
    }
}
fn main() {
    let listener = TcpListener::bind("127.0.0.1:18093").unwrap();
    for stream in listener.incoming() {
        if let Ok(s) = stream {
            thread::spawn(move || handle(s));
        }
    }
}
`);
  execFileSync("rustc", ["-O", rustSrc, "-o", rustBin]);

  // 3) Node.js Express-style middleware + router server
  const nodeSrc = path.join(TMP, "express_like.mjs");
  fs.writeFileSync(nodeSrc, `
import http from "node:http";
const routes = [
  { method: "GET", re: /^\\/$/, handler: (req, res) => res.end(JSON.stringify({ ok: true })) },
  { method: "GET", re: /^\\/users\\/([^\\/]+)$/, handler: (req, res) => res.end(JSON.stringify({ id: 42 })) },
];
const srv = http.createServer((req, res) => {
  res.setHeader("Access-Control-Allow-Origin", "*");
  res.setHeader("Content-Type", "application/json");
  const urlPath = (req.url || "/").split("?")[0];
  for (const r of routes) {
    if (r.method === req.method && r.re.test(urlPath)) return r.handler(req, res);
  }
  res.statusCode = 404;
  res.end('{"error":"not found"}');
});
srv.listen(18094, "127.0.0.1");
`);

  // Compile native C multi-thread keep-alive benchmark driver (2 threads x 32 conns)
  const loadSrc = path.join(TMP, "load_gen.c");
  const loadBin = path.join(TMP, "load_gen");
  fs.writeFileSync(loadSrc, `
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    uint16_t port;
    int conns;
    int pipeline;
    const char *path;
    double duration_s;
    uint64_t count;
    double total_lat_us;
} ThreadArg;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void *run_load(void *raw) {
    ThreadArg *ta = (ThreadArg *)raw;
    char one[256];
    int n1 = snprintf(one, sizeof(one), "GET %s HTTP/1.1\\r\\nHost: 127.0.0.1\\r\\nConnection: keep-alive\\r\\n\\r\\n", ta->path);
    int batch = ta->pipeline > 1 ? ta->pipeline : 1;
    char *req = malloc((size_t)n1 * (size_t)batch);
    for (int b = 0; b < batch; ++b) memcpy(req + b * n1, one, (size_t)n1);
    size_t rlen = (size_t)n1 * (size_t)batch;

    int *fds = malloc(sizeof(int) * (size_t)ta->conns);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ta->port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    for (int i = 0; i < ta->conns; ++i) {
        fds[i] = socket(AF_INET, SOCK_STREAM, 0);
        int on = 1;
        setsockopt(fds[i], IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        connect(fds[i], (struct sockaddr *)&addr, sizeof(addr));
    }

    char rbuf[8192];
    double end_t = now_sec() + ta->duration_s;
    uint64_t ok = 0;
    double lat = 0.0;
    while (now_sec() < end_t) {
        for (int i = 0; i < ta->conns; ++i) {
            double s0 = now_sec();
            if (send(fds[i], req, rlen, MSG_NOSIGNAL) <= 0) continue;
            int got = 0;
            while (got < batch) {
                ssize_t nr = recv(fds[i], rbuf, sizeof(rbuf), 0);
                if (nr <= 0) break;
                for (ssize_t k = 0; k + 3 < nr; ++k) {
                    if (rbuf[k] == '\\r' && rbuf[k+1] == '\\n' && rbuf[k+2] == '\\r' && rbuf[k+3] == '\\n') got++;
                }
            }
            lat += (now_sec() - s0) * 1e6;
            ok += (uint64_t)got;
        }
    }
    for (int i = 0; i < ta->conns; ++i) close(fds[i]);
    free(fds);
    free(req);
    ta->count = ok;
    ta->total_lat_us = lat;
    return NULL;
}

int main(int argc, char **argv) {
    uint16_t port = (uint16_t)atoi(argv[1]);
    const char *path = argv[2];
    int threads = atoi(argv[3]);
    int conns_per_thread = atoi(argv[4]);
    int pipeline = atoi(argv[5]);
    double dur = atof(argv[6]);
    ThreadArg args[8] = {0};
    pthread_t tids[8];
    double t0 = now_sec();
    for (int i = 0; i < threads; ++i) {
        args[i].port = port; args[i].conns = conns_per_thread; args[i].pipeline = pipeline;
        args[i].path = path; args[i].duration_s = dur;
        pthread_create(&tids[i], NULL, run_load, &args[i]);
    }
    uint64_t total = 0;
    double total_lat = 0.0;
    for (int i = 0; i < threads; ++i) {
        pthread_join(tids[i], NULL);
        total += args[i].count;
        total_lat += args[i].total_lat_us;
    }
    double el = now_sec() - t0;
    printf("{\\"rps\\":%llu,\\"total_ok\\":%llu,\\"avg_us\\":%.1f}\\n",
        (unsigned long long)((double)total / el), (unsigned long long)total, total ? (total_lat / (double)total) : 0.0);
    return 0;
}
`);
  execFileSync("clang", ["-O3", loadSrc, "-pthread", "-o", loadBin]);

  const procB = spawn(binB, [], { stdio: "ignore" });
  const scurryStart = await waitPort(18092, procB);
  const scurryIdleKb = readProcRssKb(procB.pid);
  const scurryBench = await benchKeepAlive(18092, procB.pid, "/", 50, 1500);
  const scurryNative1 = JSON.parse(execFileSync(loadBin, ["18092", "/", "2", "16", "1", "1.5"], { encoding: "utf8" }));
  const scurryNativePipe = JSON.parse(execFileSync(loadBin, ["18092", "/", "2", "16", "8", "1.5"], { encoding: "utf8" }));
  const scurryParamPipe = JSON.parse(execFileSync(loadBin, ["18092", "/users/42", "2", "16", "8", "1.5"], { encoding: "utf8" }));
  const scurryPeakAfterLoadMb = Number((readProcRssKb(procB.pid) / 1024).toFixed(2));
  procB.kill("SIGTERM");
  await new Promise((r) => procB.on("close", r));

  const procR = spawn(rustBin, [], { stdio: "ignore" });
  const rustStart = await waitPort(18093, procR);
  const rustIdleKb = readProcRssKb(procR.pid);
  const rustBench = await benchKeepAlive(18093, procR.pid, "/", 50, 1500);
  const rustNative1 = JSON.parse(execFileSync(loadBin, ["18093", "/", "2", "16", "1", "1.5"], { encoding: "utf8" }));
  const rustPeakAfterLoadMb = Number((readProcRssKb(procR.pid) / 1024).toFixed(2));
  procR.kill("SIGTERM");
  await new Promise((r) => procR.on("close", r));

  const procN = spawn(process.execPath, [nodeSrc], { stdio: "ignore" });
  const nodeStart = await waitPort(18094, procN);
  const nodeIdleKb = readProcRssKb(procN.pid);
  const nodeBench = await benchKeepAlive(18094, procN.pid, "/", 50, 1500);
  const nodeNative1 = JSON.parse(execFileSync(loadBin, ["18094", "/", "2", "16", "1", "1.5"], { encoding: "utf8" }));
  const nodePeakAfterLoadMb = Number((readProcRssKb(procN.pid) / 1024).toFixed(2));
  procN.kill("SIGTERM");
  await new Promise((r) => procN.on("close", r));

  const out = {
    functional_http_parity: true,
    functional_cold_start_ms: Number(coldStartMs.toFixed(2)),
    benchmarks: {
      scurry_noqeri_llvm: {
        binary_kb: Math.round(fs.statSync(binB).size / 1024),
        cold_start_ms: Number(scurryStart.toFixed(2)),
        idle_rss_mb: Number((scurryIdleKb / 1024).toFixed(2)),
        peak_rss_mb: Math.max(scurryBench.peak_rss_mb, scurryPeakAfterLoadMb),
        node_50conn_rps: scurryBench.rps,
        p50_ms: scurryBench.p50_ms,
        p99_ms: scurryBench.p99_ms,
        native_c_keepalive_rps: scurryNative1.rps,
        native_c_pipeline8_rps: scurryNativePipe.rps,
        native_param_pipeline8_rps: scurryParamPipe.rps,
      },
      rust_native_std: {
        binary_kb: Math.round(fs.statSync(rustBin).size / 1024),
        cold_start_ms: Number(rustStart.toFixed(2)),
        idle_rss_mb: Number((rustIdleKb / 1024).toFixed(2)),
        peak_rss_mb: Math.max(rustBench.peak_rss_mb, rustPeakAfterLoadMb),
        node_50conn_rps: rustBench.rps,
        p50_ms: rustBench.p50_ms,
        p99_ms: rustBench.p99_ms,
        native_c_keepalive_rps: rustNative1.rps,
      },
      node_express_style: {
        cold_start_ms: Number(nodeStart.toFixed(2)),
        idle_rss_mb: Number((nodeIdleKb / 1024).toFixed(2)),
        peak_rss_mb: Math.max(nodeBench.peak_rss_mb, nodePeakAfterLoadMb),
        node_50conn_rps: nodeBench.rps,
        p50_ms: nodeBench.p50_ms,
        p99_ms: nodeBench.p99_ms,
        native_c_keepalive_rps: nodeNative1.rps,
      },
    },
  };
  fs.rmSync(TMP, { recursive: true, force: true });
  console.log(JSON.stringify(out, null, 2));
}

run().catch((e) => {
  fs.rmSync(TMP, { recursive: true, force: true });
  console.error(e);
  process.exit(1);
});
