/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "scurry_core.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define SCURRY_MAX_ROUTES 128
#define SCURRY_READ_BUF 4096
#define SCURRY_WRITE_BUF 4096
#define SCURRY_ARENA_BUF 4096
#define SCURRY_RL_BUCKETS 1024
#define SCURRY_MAX_EVENTS 128
#define SCURRY_SLAB_CAP 1024
#define SCURRY_LISTEN_BACKLOG 2048
#define SCURRY_TX_BUF 8192
#define SCURRY_DRAIN_MS 250ULL

typedef struct {
    char method[12];
    size_t method_len;
    char pattern[256];
    size_t pattern_len;
    uint32_t route_id;
    int32_t default_status;
    char content_type[96];
    char *static_body;
    size_t static_body_len;
    char *prebuilt_ka;
    size_t prebuilt_ka_len;
    ScurryRouteFn fn;
    void *user_data;
} ScurryRoute;

typedef struct ScurryApp {
    ScurryRoute routes[SCURRY_MAX_ROUTES];
    size_t route_count;
    uint32_t workers;
    uint32_t worker_conn_cap;
    uint32_t max_body_bytes;
    uint32_t header_timeout_ms;
    bool enable_cors;
    char cors_origin[128];
    bool enable_rate_limit;
    uint64_t rl_window_ms;
    uint32_t rl_max_req;
    uint64_t rl_buckets[SCURRY_RL_BUCKETS];
    bool enable_static;
    char static_prefix[128];
    size_t static_prefix_len;
    char static_root[256];
    bool static_etag;
    char static_cache[96];
    bool enable_json_guard;
    bool enable_request_id;
    volatile int stop_flag;
    uint64_t total_requests;
    uint16_t bound_port;
    int wake_fds[2];
} ScurryApp;

typedef struct {
    int fd;
    uint32_t slot_idx;
    uint32_t remote_ip;
    uint64_t accepted_ms;
    size_t rx_len;
    char rx[SCURRY_READ_BUF];
    char arena[SCURRY_ARENA_BUF];
} ScurryConn;

typedef struct {
    ScurryConn *slots;
    uint32_t *free_stack;
    uint8_t *in_use;
    uint32_t cap;
    uint32_t next_fresh;
    uint32_t free_top;
    uint32_t active_count;
} ScurryWorkerSlab;

typedef struct {
    ScurryApp *app;
    int listen_fd;
    uint32_t worker_id;
} WorkerArg;

static const char *status_text(int32_t code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 303: return "See Other";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        default:  return "OK";
    }
}

static bool ascii_ieq(const char *a, size_t n, const char *b) {
    for (size_t i = 0; i < n; ++i) {
        char ca = a[i];
        char cb = b[i];
        if (!cb) return false;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return false;
    }
    return b[n] == '\0';
}

static uint32_t warmup_nofile_limit(void) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return 1024u;
    rlim_t target = 65536u;
    if (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < target) {
        target = rl.rlim_max;
    }
    if (rl.rlim_cur < target) {
        rl.rlim_cur = target;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
        if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return 1024u;
    }
    if (rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur > 65536u) return 65536u;
    return (uint32_t)rl.rlim_cur;
}

static inline void tune_client_socket(int cfd) {
    int one = 1;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef TCP_QUICKACK
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
#endif
    (void)setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
#ifdef TCP_KEEPIDLE
    int idle = 60;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
#endif
#ifdef TCP_KEEPINTVL
    int intvl = 10;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
#endif
#ifdef TCP_KEEPCNT
    int cnt = 3;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
}

static int create_listener(const char *host, uint16_t port, uint16_t *out_port, bool reuse_port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
    if (reuse_port) (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#else
    (void)reuse_port;
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!host || !host[0] || strcmp(host, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, SCURRY_LISTEN_BACKLOG) != 0) {
        close(fd);
        return -1;
    }
    if (out_port) {
        socklen_t alen = sizeof(addr);
        if (getsockname(fd, (struct sockaddr *)&addr, &alen) == 0) {
            *out_port = ntohs(addr.sin_port);
        }
    }
    return fd;
}

static bool write_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int r = poll(&pfd, 1, 2000);
            if (r <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
        } else {
            return false;
        }
    }
    return true;
}

static const char *negotiate_content_type(const ScurryRequestCtx *ctx, const char *default_type) {
    if (ctx->accept_len > 0) {
        if (ctx->accept_len >= 17 && memmem(ctx->accept, ctx->accept_len, "application/nqonl", 17)) {
            return "application/nqonl";
        }
        if (ctx->accept_len >= 16 && memmem(ctx->accept, ctx->accept_len, "application/nqon", 16)) {
            return "application/nqon";
        }
        if (ctx->accept_len >= 9 && memmem(ctx->accept, ctx->accept_len, "text/nqsv", 9)) {
            return "text/nqsv";
        }
    }
    return default_type ? default_type : "application/json";
}

static inline size_t fast_append_lit(char *dst, size_t pos, size_t cap, const char *s, size_t n) {
    if (pos + n > cap) return pos;
    memcpy(dst + pos, s, n);
    return pos + n;
}

static inline size_t fast_append_u64(char *dst, size_t pos, size_t cap, uint64_t val) {
    char tmp[24];
    size_t ti = 0;
    if (val == 0) {
        tmp[ti++] = '0';
    } else {
        while (val > 0) {
            tmp[ti++] = (char)('0' + (val % 10ULL));
            val /= 10ULL;
        }
    }
    if (pos + ti > cap) return pos;
    while (ti > 0) dst[pos++] = tmp[--ti];
    return pos;
}

static size_t format_http_response(char *hdr, size_t cap, ScurryApp *app, uint64_t req_seq, int32_t status, const char *ctype, const char *etag, const char *cache_ctl, size_t body_len, bool keep_alive) {
    size_t pos = 0;
    pos = fast_append_lit(hdr, pos, cap, "HTTP/1.1 ", 9);
    pos = fast_append_u64(hdr, pos, cap, (uint64_t)status);
    pos = fast_append_lit(hdr, pos, cap, " ", 1);
    const char *st = status_text(status);
    pos = fast_append_lit(hdr, pos, cap, st, strlen(st));
    pos = fast_append_lit(hdr, pos, cap, "\r\nContent-Type: ", 16);
    const char *ct = ctype ? ctype : "text/plain; charset=utf-8";
    pos = fast_append_lit(hdr, pos, cap, ct, strlen(ct));
    pos = fast_append_lit(hdr, pos, cap, "\r\nContent-Length: ", 18);
    pos = fast_append_u64(hdr, pos, cap, (uint64_t)body_len);
    if (keep_alive) pos = fast_append_lit(hdr, pos, cap, "\r\nConnection: keep-alive", 24);
    else            pos = fast_append_lit(hdr, pos, cap, "\r\nConnection: close", 19);
    pos = fast_append_lit(hdr, pos, cap, "\r\nX-Content-Type-Options: nosniff\r\n", 35);
    if (app->enable_cors) {
        pos = fast_append_lit(hdr, pos, cap, "Access-Control-Allow-Origin: ", 29);
        pos = fast_append_lit(hdr, pos, cap, app->cors_origin, strlen(app->cors_origin));
        pos = fast_append_lit(hdr, pos, cap, "\r\n", 2);
    }
    if (app->enable_request_id) {
        pos = fast_append_lit(hdr, pos, cap, "X-Request-Id: sc-", 17);
        pos = fast_append_u64(hdr, pos, cap, req_seq);
        pos = fast_append_lit(hdr, pos, cap, "\r\n", 2);
    }
    if (etag && etag[0]) {
        pos = fast_append_lit(hdr, pos, cap, "ETag: ", 6);
        pos = fast_append_lit(hdr, pos, cap, etag, strlen(etag));
        pos = fast_append_lit(hdr, pos, cap, "\r\n", 2);
    }
    if (cache_ctl && cache_ctl[0]) {
        pos = fast_append_lit(hdr, pos, cap, "Cache-Control: ", 15);
        pos = fast_append_lit(hdr, pos, cap, cache_ctl, strlen(cache_ctl));
        pos = fast_append_lit(hdr, pos, cap, "\r\n", 2);
    }
    pos = fast_append_lit(hdr, pos, cap, "\r\n", 2);
    return pos;
}

static bool tx_flush(int fd, char *tx_buf, size_t *tx_len) {
    if (!tx_buf || !tx_len || *tx_len == 0) return true;
    bool ok = write_all(fd, tx_buf, *tx_len);
    *tx_len = 0;
    return ok;
}

static bool tx_emit(int fd, char *tx_buf, size_t tx_cap, size_t *tx_len, const char *data, size_t len, bool defer_flush) {
    if (len == 0) return true;
    if (tx_buf && tx_len && (defer_flush || *tx_len > 0)) {
        if (*tx_len + len <= tx_cap) {
            memcpy(tx_buf + *tx_len, data, len);
            *tx_len += len;
            return true;
        }
        if (!tx_flush(fd, tx_buf, tx_len)) return false;
        if (defer_flush && len <= tx_cap) {
            memcpy(tx_buf, data, len);
            *tx_len = len;
            return true;
        }
    }
    return write_all(fd, data, len);
}

static bool send_http_response_buf(int fd, ScurryApp *app, uint64_t req_seq, int32_t status, const char *ctype, const char *etag, const char *cache_ctl, const char *body, size_t body_len, bool keep_alive, bool is_head, char *tx_buf, size_t tx_cap, size_t *tx_len, bool defer_flush) {
    if (!scurry_zig_status_valid(status)) status = 500;
    char hdr[2048];
    size_t pos = format_http_response(hdr, sizeof(hdr), app, req_seq, status, ctype, etag, cache_ctl, body_len, keep_alive);
    if (pos == 0 || pos >= sizeof(hdr)) return false;

    if (!is_head && body && body_len > 0 && body_len <= 1400 && pos + body_len <= sizeof(hdr)) {
        memcpy(hdr + pos, body, body_len);
        return tx_emit(fd, tx_buf, tx_cap, tx_len, hdr, pos + body_len, defer_flush);
    }
    if (tx_len && *tx_len > 0 && !tx_flush(fd, tx_buf, tx_len)) return false;
    if (!write_all(fd, hdr, pos)) return false;
    if (!is_head && body && body_len > 0) {
        return write_all(fd, body, body_len);
    }
    return true;
}

static bool send_http_response(int fd, ScurryApp *app, uint64_t req_seq, int32_t status, const char *ctype, const char *etag, const char *cache_ctl, const char *body, size_t body_len, bool keep_alive, bool is_head) {
    return send_http_response_buf(fd, app, req_seq, status, ctype, etag, cache_ctl, body, body_len, keep_alive, is_head, NULL, 0, NULL, false);
}

static bool try_serve_static(int fd, ScurryApp *app, uint64_t req_seq, const ScurryRequestCtx *ctx, const char *if_none_match, size_t inm_len, bool keep_alive, bool is_head) {
    if (!app->enable_static || ctx->path_len < app->static_prefix_len) return false;
    if (app->static_prefix_len > 1 && memcmp(ctx->path, app->static_prefix, app->static_prefix_len) != 0) return false;
    const char *rel_raw = ctx->path + (app->static_prefix_len > 1 ? app->static_prefix_len : 0);
    size_t rel_raw_len = ctx->path_len - (app->static_prefix_len > 1 ? app->static_prefix_len : 0);
    if (rel_raw_len == 0) { rel_raw = "/"; rel_raw_len = 1; }

    char rel[512];
    intptr_t rel_len = scurry_rs_safe_relpath((const uint8_t *)rel_raw, rel_raw_len, (uint8_t *)rel, sizeof(rel) - 1);
    if (rel_len <= 0) {
        send_http_response(fd, app, req_seq, 403, "application/json", NULL, NULL, "{\"error\":\"forbidden\"}", 21, keep_alive, is_head);
        return true;
    }
    rel[rel_len] = '\0';
    char full_path[1024];
    int plen = snprintf(full_path, sizeof(full_path), "%s/%s", app->static_root, rel);
    if (plen <= 0 || (size_t)plen >= sizeof(full_path)) return false;

    struct stat st;
    int ffd = open(full_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (ffd < 0 || fstat(ffd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (ffd >= 0) close(ffd);
        return false;
    }

    char etag[64] = {0};
    if (app->static_etag) {
        size_t elen = scurry_rs_etag_format((uint64_t)st.st_size, (uint64_t)st.st_mtim.tv_sec * 1000000000ULL + (uint64_t)st.st_mtim.tv_nsec, (uint8_t *)etag, sizeof(etag) - 1);
        etag[elen] = '\0';
        if (inm_len == elen && if_none_match && memcmp(if_none_match, etag, elen) == 0) {
            close(ffd);
            send_http_response(fd, app, req_seq, 304, "text/plain; charset=utf-8", etag, app->static_cache, NULL, 0, keep_alive, true);
            return true;
        }
    }

    const char *ctype = "application/octet-stream";
    const char *dot = strrchr(rel, '.');
    if (dot) {
        if (strcmp(dot, ".html") == 0) ctype = "text/html; charset=utf-8";
        else if (strcmp(dot, ".css") == 0) ctype = "text/css; charset=utf-8";
        else if (strcmp(dot, ".js") == 0 || strcmp(dot, ".mjs") == 0) ctype = "application/javascript; charset=utf-8";
        else if (strcmp(dot, ".json") == 0) ctype = "application/json";
        else if (strcmp(dot, ".nqon") == 0) ctype = "application/nqon";
        else if (strcmp(dot, ".txt") == 0) ctype = "text/plain; charset=utf-8";
    }

    char hdr[1024];
    int hn = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\nCache-Control: %s\r\n%s%s%sConnection: %s\r\nX-Content-Type-Options: nosniff\r\n\r\n",
        ctype, (long long)st.st_size, app->static_cache[0] ? app->static_cache : "public, max-age=60",
        etag[0] ? "ETag: " : "", etag[0] ? etag : "", etag[0] ? "\r\n" : "",
        keep_alive ? "keep-alive" : "close");
    if (hn > 0 && write_all(fd, hdr, (size_t)hn) && !is_head && st.st_size > 0) {
        off_t off = 0;
        while (off < st.st_size) {
            ssize_t w = sendfile(fd, ffd, &off, (size_t)(st.st_size - off));
            if (w <= 0) {
                if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                break;
            }
        }
    }
    close(ffd);
    return true;
}

static bool handle_request(ScurryApp *app, ScurryConn *conn, const char *buf, size_t avail, uint32_t worker_id, uint64_t *worker_reqs, size_t *consumed_out, bool *keep_alive_out, bool force_close, char *tx_buf, size_t tx_cap, size_t *tx_len) {
    intptr_t hdr_end = scurry_rs_find_crlfcrlf((const uint8_t *)buf, avail);
    if (hdr_end < 0) {
        if (avail >= SCURRY_READ_BUF) {
            (void)tx_flush(conn->fd, tx_buf, tx_len);
            send_http_response(conn->fd, app, 0, 431, "application/json", NULL, NULL, "{\"error\":\"headers too large\"}", 29, false, false);
            *keep_alive_out = false;
            return false;
        }
        return false; /* Need more bytes */
    }

    size_t hlen = (size_t)hdr_end;
    ScurryReqLine rl;
    if (scurry_rs_parse_req_line((const uint8_t *)buf, hlen, &rl) != 1) {
        (void)tx_flush(conn->fd, tx_buf, tx_len);
        send_http_response(conn->fd, app, 0, 400, "application/json", NULL, NULL, "{\"error\":\"bad request\"}", 23, false, false);
        *keep_alive_out = false;
        return false;
    }

    const char *method = rl.method;
    size_t mlen = rl.method_len;
    const char *path = rl.path;
    size_t path_len = rl.path_len;
    const char *query = rl.query;
    size_t query_len = rl.query_len;
    bool keep_alive = (rl.version_minor != 0) && !force_close;

    size_t content_len = 0;
    const char *accept = NULL; size_t accept_len = 0;
    const char *ctype = NULL; size_t ctype_len = 0;
    const char *inm = NULL; size_t inm_len = 0;

    size_t pos = rl.line_end + 2;
    while (pos + 2 < hlen) {
        intptr_t nl_rel = scurry_rs_find_byte((const uint8_t *)(buf + pos), hlen - pos, '\r');
        if (nl_rel <= 0) break;
        size_t nl = pos + (size_t)nl_rel;
        if (nl == pos) break;
        intptr_t col_rel = scurry_rs_find_byte((const uint8_t *)(buf + pos), nl - pos, ':');
        if (col_rel > 0) {
            size_t kn = (size_t)col_rel;
            const char *k = buf + pos;
            const char *v = buf + pos + kn + 1;
            size_t vn = nl - (pos + kn + 1);
            while (vn > 0 && (*v == ' ' || *v == '\t')) { ++v; --vn; }
            if (kn == 14 && ascii_ieq(k, kn, "content-length")) {
                int64_t parsed_cl = scurry_zig_validate_content_length((const uint8_t *)v, vn, app->max_body_bytes);
                if (parsed_cl == -1) {
                    (void)tx_flush(conn->fd, tx_buf, tx_len);
                    send_http_response(conn->fd, app, 0, 413, "application/json", NULL, NULL, "{\"error\":\"payload too large\"}", 29, false, false);
                    *keep_alive_out = false;
                    return false;
                } else if (parsed_cl < 0) {
                    (void)tx_flush(conn->fd, tx_buf, tx_len);
                    send_http_response(conn->fd, app, 0, 400, "application/json", NULL, NULL, "{\"error\":\"invalid content-length\"}", 34, false, false);
                    *keep_alive_out = false;
                    return false;
                }
                content_len = (size_t)parsed_cl;
            } else if (kn == 10 && ascii_ieq(k, kn, "connection")) {
                if (vn == 5 && ascii_ieq(v, vn, "close")) keep_alive = false;
                else if (vn == 10 && ascii_ieq(v, vn, "keep-alive") && !force_close) keep_alive = true;
            } else if (kn == 6 && ascii_ieq(k, kn, "accept")) {
                accept = v; accept_len = vn;
            } else if (kn == 12 && ascii_ieq(k, kn, "content-type")) {
                ctype = v; ctype_len = vn;
            } else if (kn == 13 && ascii_ieq(k, kn, "if-none-match")) {
                inm = v; inm_len = vn;
            }
        }
        pos = nl + 2;
    }

    size_t total_len = hlen + content_len;
    if (avail < total_len) {
        return false; /* Wait for full body */
    }

    *consumed_out = total_len;
    *keep_alive_out = keep_alive;
    bool has_more = (total_len < avail) && keep_alive;

    uint64_t local_cnt = ++(*worker_reqs);
    uint64_t seq = ((uint64_t)worker_id << 48) | local_cnt;
    if ((local_cnt & 127ULL) == 0ULL) {
        __atomic_add_fetch(&app->total_requests, 128ULL, __ATOMIC_RELAXED);
    }

    if (app->enable_rate_limit) {
        uint64_t now = scurry_zig_now_ms();
        if (!scurry_rs_rate_limit_check(app->rl_buckets, SCURRY_RL_BUCKETS, (uint64_t)conn->remote_ip + 1ULL, now, app->rl_window_ms, app->rl_max_req)) {
            send_http_response_buf(conn->fd, app, seq, 429, "application/json", NULL, NULL, "{\"error\":\"rate limit exceeded\"}", 31, keep_alive, false, tx_buf, tx_cap, tx_len, has_more);
            return true;
        }
    }

    if (app->enable_json_guard && ctype && ctype_len >= 16 && memmem(ctype, ctype_len, "application/json", 16) && content_len > 0) {
        if (!scurry_rs_validate_json_fast((const uint8_t *)(buf + hlen), content_len)) {
            send_http_response_buf(conn->fd, app, seq, 400, "application/json", NULL, NULL, "{\"error\":\"invalid json body\"}", 29, keep_alive, false, tx_buf, tx_cap, tx_len, has_more);
            return true;
        }
    }

    bool is_head = (mlen == 4 && memcmp(method, "HEAD", 4) == 0);
    if (mlen == 7 && memcmp(method, "OPTIONS", 7) == 0 && app->enable_cors) {
        send_http_response_buf(conn->fd, app, seq, 204, "text/plain; charset=utf-8", NULL, NULL, NULL, 0, keep_alive, true, tx_buf, tx_cap, tx_len, has_more);
        return true;
    }

    ScurryRequestCtx ctx;
    ctx.method = method; ctx.method_len = mlen;
    ctx.path = path; ctx.path_len = path_len;
    ctx.query = query; ctx.query_len = query_len;
    ctx.body = buf + hlen; ctx.body_len = content_len;
    ctx.accept = accept; ctx.accept_len = accept_len;
    ctx.content_type = ctype; ctx.content_type_len = ctype_len;
    ctx.param_count = 0;
    ctx.arena = conn->arena;
    ctx.arena_cap = sizeof(conn->arena);
    ctx.arena_used = 0; /* O(1) Leash arena reset per request without memset */

    ScurryRoute *matched = NULL;
    const char *match_method = is_head ? "GET" : method;
    size_t match_mlen = is_head ? 3 : mlen;

    for (size_t i = 0; i < app->route_count; ++i) {
        ScurryRoute *r = &app->routes[i];
        bool m_ok = (r->method_len == 3 && memcmp(r->method, "ALL", 3) == 0) ||
                    (r->method_len == match_mlen && memcmp(r->method, match_method, match_mlen) == 0);
        if (!m_ok) continue;
        intptr_t pcnt = scurry_rs_match_route((const uint8_t *)r->pattern, r->pattern_len,
                                              (const uint8_t *)path, path_len,
                                              ctx.param_starts, ctx.param_lens, 8);
        if (pcnt >= 0) {
            ctx.param_count = (size_t)pcnt;
            ctx.route_id = r->route_id;
            matched = r;
            break;
        }
    }

    if (!matched) {
        if ((mlen == 3 && memcmp(method, "GET", 3) == 0) || is_head) {
            if (app->enable_static) {
                (void)tx_flush(conn->fd, tx_buf, tx_len);
                if (try_serve_static(conn->fd, app, seq, &ctx, inm, inm_len, keep_alive, is_head)) {
                    return true;
                }
            }
        }
        send_http_response_buf(conn->fd, app, seq, 404, "application/json", NULL, NULL, "{\"error\":\"not found\"}", 21, keep_alive, is_head, tx_buf, tx_cap, tx_len, has_more);
        return true;
    }

    if (!matched->fn && keep_alive && !is_head && !app->enable_request_id && accept_len == 0 && matched->prebuilt_ka) {
        tx_emit(conn->fd, tx_buf, tx_cap, tx_len, matched->prebuilt_ka, matched->prebuilt_ka_len, has_more);
        return true;
    }

    ctx.status = matched->default_status ? matched->default_status : 200;
    ctx.res_type = matched->content_type[0] ? matched->content_type : "application/json";
    ctx.res_body = matched->static_body;
    ctx.res_len = matched->static_body_len;
    ctx.err_code = 0;

    if (matched->fn) {
        int32_t rc = matched->fn(&ctx, matched->user_data);
        if (rc < 0) {
            char eb[96];
            int en = snprintf(eb, sizeof(eb), "{\"error\":\"internal\",\"code\":%d}", (int)rc);
            send_http_response_buf(conn->fd, app, seq, 500, "application/json", NULL, NULL, eb, (size_t)en, keep_alive, is_head, tx_buf, tx_cap, tx_len, has_more);
            return true;
        }
    }
    const char *final_type = negotiate_content_type(&ctx, ctx.res_type);
    send_http_response_buf(conn->fd, app, seq, ctx.status, final_type, NULL, NULL, ctx.res_body, ctx.res_len, keep_alive, is_head, tx_buf, tx_cap, tx_len, has_more);
    return true;
}

static bool slab_init(ScurryWorkerSlab *slab, uint32_t cap) {
    slab->slots = (ScurryConn *)calloc(cap, sizeof(ScurryConn));
    slab->free_stack = (uint32_t *)malloc((size_t)cap * sizeof(uint32_t));
    slab->in_use = (uint8_t *)calloc(cap, sizeof(uint8_t));
    if (!slab->slots || !slab->free_stack || !slab->in_use) {
        free(slab->slots);
        free(slab->free_stack);
        free(slab->in_use);
        slab->slots = NULL;
        slab->free_stack = NULL;
        slab->in_use = NULL;
        return false;
    }
    slab->cap = cap;
    slab->next_fresh = 0;
    slab->free_top = 0;
    slab->active_count = 0;
    return true;
}

static inline ScurryConn *slab_acquire(ScurryWorkerSlab *slab) {
    if (slab->active_count >= slab->cap) return NULL;
    uint32_t idx = (slab->free_top > 0) ? slab->free_stack[--slab->free_top] : slab->next_fresh++;
    slab->in_use[idx] = 1;
    slab->active_count++;
    ScurryConn *c = &slab->slots[idx];
    c->slot_idx = idx;
    return c;
}

static inline void slab_release(ScurryWorkerSlab *slab, ScurryConn *c) {
    uint32_t idx = c->slot_idx;
    if (idx < slab->cap && slab->in_use[idx]) {
        slab->in_use[idx] = 0;
        slab->free_stack[slab->free_top++] = idx;
        slab->active_count--;
    }
}

static void slab_destroy(ScurryWorkerSlab *slab, int ep) {
    for (uint32_t i = 0; i < slab->next_fresh; ++i) {
        if (slab->in_use[i]) {
            if (slab->slots[i].fd >= 0) {
                epoll_ctl(ep, EPOLL_CTL_DEL, slab->slots[i].fd, NULL);
                close(slab->slots[i].fd);
                slab->slots[i].fd = -1;
            }
            slab->in_use[i] = 0;
        }
    }
    free(slab->slots);
    free(slab->free_stack);
    free(slab->in_use);
}

static bool process_conn_io(ScurryApp *app, ScurryWorkerSlab *slab, int ep, ScurryConn *c, uint32_t ev_mask, uint64_t tick_ms, uint32_t worker_id, uint64_t *worker_reqs, bool draining, char *tx_buf, size_t tx_cap) {
    bool close_conn = (ev_mask & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) != 0;
    size_t tx_len = 0;
    while (!close_conn) {
        size_t avail_space = sizeof(c->rx) - c->rx_len;
        if (avail_space == 0) {
            close_conn = true;
            break;
        }
        ssize_t nr = recv(c->fd, c->rx + c->rx_len, avail_space, 0);
        if (nr > 0) {
            c->rx_len += (size_t)nr;
            c->accepted_ms = tick_ms;
            size_t rx_off = 0;
            while (rx_off < c->rx_len) {
                size_t consumed = 0;
                bool keep_alive = true;
                if (!handle_request(app, c, c->rx + rx_off, c->rx_len - rx_off, worker_id, worker_reqs, &consumed, &keep_alive, draining, tx_buf, tx_cap, &tx_len)) {
                    if (!keep_alive) close_conn = true;
                    break;
                }
                rx_off += consumed;
                if (!keep_alive) {
                    close_conn = true;
                    break;
                }
            }
            if (!tx_flush(c->fd, tx_buf, &tx_len)) {
                close_conn = true;
            }
            if (rx_off == c->rx_len) {
                c->rx_len = 0;
                if (close_conn) break;
                if ((size_t)nr < avail_space) break;
            } else if (rx_off > 0) {
                memmove(c->rx, c->rx + rx_off, c->rx_len - rx_off);
                c->rx_len -= rx_off;
                if ((size_t)nr < avail_space) break;
            }
            if (close_conn) break;
        } else if (nr == 0) {
            close_conn = true;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
#ifdef TCP_QUICKACK
                if (c->rx_len > 0) {
                    int one = 1;
                    (void)setsockopt(c->fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
                }
#endif
                break;
            }
            if (errno == EINTR) continue;
            close_conn = true;
        }
    }
    if (!close_conn && c->rx_len > 0 && app->header_timeout_ms > 0) {
        if (scurry_zig_deadline_expired(c->accepted_ms, app->header_timeout_ms, tick_ms)) {
            close_conn = true;
        }
    }
    if (close_conn) {
        epoll_ctl(ep, EPOLL_CTL_DEL, c->fd, NULL);
        close(c->fd);
        c->fd = -1;
        slab_release(slab, c);
        return false;
    }
    return true;
}

static void *worker_main(void *raw) {
    WorkerArg *wa = (WorkerArg *)raw;
    ScurryApp *app = wa->app;
    int lfd = wa->listen_fd;
    uint32_t worker_id = wa->worker_id;
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) return NULL;

    uint32_t slab_cap = app->worker_conn_cap ? app->worker_conn_cap : 256u;
    ScurryWorkerSlab slab;
    if (!slab_init(&slab, slab_cap)) {
        close(ep);
        return NULL;
    }

    struct epoll_event ev;
    ev.events = EPOLLIN;
    ev.data.ptr = NULL;
    epoll_ctl(ep, EPOLL_CTL_ADD, lfd, &ev);

    if (app->wake_fds[0] >= 0) {
        struct epoll_event wev;
        wev.events = EPOLLIN;
        wev.data.ptr = (void *)1;
        epoll_ctl(ep, EPOLL_CTL_ADD, app->wake_fds[0], &wev);
    }

    struct epoll_event events[SCURRY_MAX_EVENTS];
    char tx_buf[SCURRY_TX_BUF];
    uint64_t worker_reqs = 0;

    while (!__atomic_load_n(&app->stop_flag, __ATOMIC_ACQUIRE)) {
        int n = epoll_wait(ep, events, SCURRY_MAX_EVENTS, 50);
        if (n <= 0) continue;
        uint64_t tick_ms = scurry_zig_now_ms();
        for (int i = 0; i < n; ++i) {
            if (events[i].data.ptr == (void *)1) {
                if (__atomic_load_n(&app->stop_flag, __ATOMIC_ACQUIRE)) {
                    break;
                }
                char drain[16];
                while (read(app->wake_fds[0], drain, sizeof(drain)) > 0) {}
                continue;
            }
            if (events[i].data.ptr == NULL) {
                for (;;) {
                    struct sockaddr_in peer;
                    socklen_t plen = sizeof(peer);
                    int cfd = accept4(lfd, (struct sockaddr *)&peer, &plen, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (cfd < 0) break;
                    ScurryConn *c = slab_acquire(&slab);
                    if (!c) {
                        static const char busy_resp[] = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                        ssize_t ignored = send(cfd, busy_resp, sizeof(busy_resp) - 1, MSG_NOSIGNAL);
                        (void)ignored;
                        close(cfd);
                        continue;
                    }
                    tune_client_socket(cfd);
                    c->fd = cfd;
                    c->remote_ip = peer.sin_addr.s_addr;
                    c->accepted_ms = tick_ms;
                    c->rx_len = 0;
                    struct epoll_event cev;
                    cev.events = EPOLLIN | EPOLLRDHUP;
                    cev.data.ptr = c;
                    if (epoll_ctl(ep, EPOLL_CTL_ADD, cfd, &cev) != 0) {
                        close(cfd);
                        c->fd = -1;
                        slab_release(&slab, c);
                    }
                }
                continue;
            }

            ScurryConn *c = (ScurryConn *)events[i].data.ptr;
            (void)process_conn_io(app, &slab, ep, c, events[i].events, tick_ms, worker_id, &worker_reqs, false, tx_buf, sizeof(tx_buf));
        }
    }

    /* Clean worker drain on SIGTERM/SIGINT: stop accepting and finish any in-flight readable requests */
    epoll_ctl(ep, EPOLL_CTL_DEL, lfd, NULL);
    if (app->wake_fds[0] >= 0) {
        epoll_ctl(ep, EPOLL_CTL_DEL, app->wake_fds[0], NULL);
    }
    if (slab.active_count > 0) {
        uint64_t drain_deadline = scurry_zig_now_ms() + SCURRY_DRAIN_MS;
        while (slab.active_count > 0) {
            uint64_t now_ms = scurry_zig_now_ms();
            if (now_ms >= drain_deadline) break;
            int n = epoll_wait(ep, events, SCURRY_MAX_EVENTS, 10);
            if (n <= 0) break;
            for (int i = 0; i < n; ++i) {
                ScurryConn *c = (ScurryConn *)events[i].data.ptr;
                if (!c || c == (void *)1) continue;
                (void)process_conn_io(app, &slab, ep, c, events[i].events, now_ms, worker_id, &worker_reqs, true, tx_buf, sizeof(tx_buf));
            }
        }
    }

    uint64_t rem = worker_reqs & 127ULL;
    if (rem) {
        __atomic_add_fetch(&app->total_requests, rem, __ATOMIC_RELAXED);
    }
    slab_destroy(&slab, ep);
    close(ep);
    return NULL;
}

static ScurryApp *g_active_app = NULL;
static void on_sigint(int sig) {
    (void)sig;
    if (g_active_app) scurry_nat_stop((uintptr_t)g_active_app);
}

uintptr_t scurry_nat_app_new(uint32_t workers, uint32_t max_body_bytes, uint32_t header_timeout_ms) {
    ScurryApp *app = (ScurryApp *)calloc(1, sizeof(ScurryApp));
    if (!app) return 0;
    app->workers = workers ? workers : 1;
    if (app->workers > 16) app->workers = 16;
    app->max_body_bytes = max_body_bytes ? max_body_bytes : (1024u * 1024u);
    app->header_timeout_ms = header_timeout_ms ? header_timeout_ms : 5000u;
    if (pipe2(app->wake_fds, O_NONBLOCK | O_CLOEXEC) != 0) {
        app->wake_fds[0] = -1; app->wake_fds[1] = -1;
    }
    return (uintptr_t)app;
}

int32_t scurry_nat_route_add(uintptr_t app_handle, const char *method, const char *pattern, uint32_t route_id, int32_t status, const char *content_type, const char *static_body, ScurryRouteFn fn, void *user_data) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app || !method || !pattern || app->route_count >= SCURRY_MAX_ROUTES) return 0;
    ScurryRoute *r = &app->routes[app->route_count++];
    memset(r, 0, sizeof(*r));
    strncpy(r->method, method, sizeof(r->method) - 1);
    r->method_len = strlen(r->method);
    strncpy(r->pattern, pattern, sizeof(r->pattern) - 1);
    r->pattern_len = strlen(r->pattern);
    r->route_id = route_id;
    r->default_status = status ? status : 200;
    if (content_type) strncpy(r->content_type, content_type, sizeof(r->content_type) - 1);
    if (static_body) {
        r->static_body = strdup(static_body);
        r->static_body_len = strlen(static_body);
    }
    r->fn = fn;
    r->user_data = user_data;
    return 1;
}

int32_t scurry_nat_use_cors(uintptr_t app_handle, const char *allow_origin) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return 0;
    app->enable_cors = true;
    strncpy(app->cors_origin, (allow_origin && allow_origin[0]) ? allow_origin : "*", sizeof(app->cors_origin) - 1);
    return 1;
}

int32_t scurry_nat_use_rate_limit(uintptr_t app_handle, uint64_t window_ms, uint32_t max_requests) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return 0;
    app->enable_rate_limit = true;
    app->rl_window_ms = window_ms ? window_ms : 60000ULL;
    app->rl_max_req = max_requests ? max_requests : 100u;
    return 1;
}

int32_t scurry_nat_use_static(uintptr_t app_handle, const char *mount_prefix, const char *root_dir, int32_t enable_etag, const char *cache_control) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app || !root_dir) return 0;
    app->enable_static = true;
    strncpy(app->static_prefix, (mount_prefix && mount_prefix[0]) ? mount_prefix : "/", sizeof(app->static_prefix) - 1);
    app->static_prefix_len = strlen(app->static_prefix);
    strncpy(app->static_root, root_dir, sizeof(app->static_root) - 1);
    app->static_etag = enable_etag != 0;
    if (cache_control) strncpy(app->static_cache, cache_control, sizeof(app->static_cache) - 1);
    return 1;
}

int32_t scurry_nat_use_json_guard(uintptr_t app_handle, uint32_t max_bytes) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return 0;
    app->enable_json_guard = true;
    if (max_bytes) app->max_body_bytes = max_bytes;
    return 1;
}

int32_t scurry_nat_use_request_id(uintptr_t app_handle, int32_t enabled) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return 0;
    app->enable_request_id = enabled != 0;
    return 1;
}

int32_t scurry_nat_ctx_set_response(ScurryRequestCtx *ctx, int32_t status, const char *content_type, const char *body, size_t body_len) {
    if (!ctx || !scurry_zig_status_valid(status)) return 0;
    ctx->status = status;
    if (content_type) ctx->res_type = content_type;
    if (body && body_len > 0 && body_len <= ctx->arena_cap - ctx->arena_used) {
        char *dst = ctx->arena + ctx->arena_used;
        memcpy(dst, body, body_len);
        ctx->arena_used += body_len;
        ctx->res_body = dst;
        ctx->res_len = body_len;
    } else {
        ctx->res_body = body;
        ctx->res_len = body_len;
    }
    return 1;
}

int32_t scurry_nat_listen(uintptr_t app_handle, const char *host, uint16_t port) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return -1;
    g_active_app = app;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    __atomic_store_n(&app->stop_flag, 0, __ATOMIC_RELEASE);
    if (app->wake_fds[0] >= 0) {
        char drain[16];
        while (read(app->wake_fds[0], drain, sizeof(drain)) > 0) {}
    }

    uint32_t nofile = warmup_nofile_limit();
    uint32_t usable_fds = (nofile > 64u) ? (nofile - 64u) : 32u;
    uint32_t per_worker_cap = usable_fds / app->workers;
    if (per_worker_cap > SCURRY_SLAB_CAP) per_worker_cap = SCURRY_SLAB_CAP;
    if (per_worker_cap < 32u) per_worker_cap = 32u;
    app->worker_conn_cap = per_worker_cap;

    for (size_t i = 0; i < app->route_count; ++i) {
        ScurryRoute *r = &app->routes[i];
        if (!r->fn && !r->prebuilt_ka && r->static_body && r->static_body_len <= 1400) {
            char hdr[2048];
            int32_t st = r->default_status ? r->default_status : 200;
            const char *ct = r->content_type[0] ? r->content_type : "application/json";
            size_t hlen = format_http_response(hdr, sizeof(hdr), app, 0, st, ct, NULL, NULL, r->static_body_len, true);
            if (hlen > 0 && hlen + r->static_body_len <= sizeof(hdr)) {
                r->prebuilt_ka_len = hlen + r->static_body_len;
                r->prebuilt_ka = (char *)malloc(r->prebuilt_ka_len);
                if (r->prebuilt_ka) {
                    memcpy(r->prebuilt_ka, hdr, hlen);
                    memcpy(r->prebuilt_ka + hlen, r->static_body, r->static_body_len);
                }
            }
        }
    }

    uint16_t bound = port;
    int first_fd = create_listener(host, port, &bound, app->workers > 1);
    if (first_fd < 0) return -1;
    app->bound_port = bound;

    WorkerArg args[16];
    pthread_t tids[16];
    args[0].app = app;
    args[0].listen_fd = first_fd;
    args[0].worker_id = 0;

    for (uint32_t i = 1; i < app->workers; ++i) {
        int lfd = create_listener(host, bound, NULL, true);
        if (lfd < 0) lfd = first_fd;
        args[i].app = app;
        args[i].listen_fd = lfd;
        args[i].worker_id = i;
        pthread_create(&tids[i], NULL, worker_main, &args[i]);
    }
    worker_main(&args[0]);
    for (uint32_t i = 1; i < app->workers; ++i) {
        pthread_join(tids[i], NULL);
        if (args[i].listen_fd != first_fd) close(args[i].listen_fd);
    }
    close(first_fd);
    return 0;
}

int32_t scurry_nat_bound_port(uintptr_t app_handle) {
    ScurryApp *app = (ScurryApp *)app_handle;
    return app ? (int32_t)app->bound_port : -1;
}

uint64_t scurry_nat_total_requests(uintptr_t app_handle) {
    ScurryApp *app = (ScurryApp *)app_handle;
    return app ? __atomic_load_n(&app->total_requests, __ATOMIC_RELAXED) : 0;
}

void scurry_nat_stop(uintptr_t app_handle) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return;
    __atomic_store_n(&app->stop_flag, 1, __ATOMIC_RELEASE);
    if (app->wake_fds[1] >= 0) {
        char b = 1;
        ssize_t ignored = write(app->wake_fds[1], &b, 1);
        (void)ignored;
    }
}

void scurry_nat_app_free(uintptr_t app_handle) {
    ScurryApp *app = (ScurryApp *)app_handle;
    if (!app) return;
    for (size_t i = 0; i < app->route_count; ++i) {
        free(app->routes[i].static_body);
        free(app->routes[i].prebuilt_ka);
    }
    if (app->wake_fds[0] >= 0) close(app->wake_fds[0]);
    if (app->wake_fds[1] >= 0) close(app->wake_fds[1]);
    free(app);
}
