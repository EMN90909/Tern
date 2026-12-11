/* SPDX-License-Identifier: MIT */
#ifndef SCURRY_CORE_H
#define SCURRY_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *method;
    size_t method_len;
    const char *path;
    size_t path_len;
    const char *query;
    size_t query_len;
    const char *version;
    size_t version_len;
    size_t line_end;
    int32_t version_minor;
} ScurryReqLine;

/* Rust scurry_rs exports */
intptr_t scurry_rs_find_byte(const uint8_t *buf, size_t len, uint8_t needle);
int32_t  scurry_rs_parse_req_line(const uint8_t *buf, size_t len, ScurryReqLine *out);
intptr_t scurry_rs_find_crlfcrlf(const uint8_t *buf, size_t len);
intptr_t scurry_rs_url_decode(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap, int32_t plus_as_space);
intptr_t scurry_rs_safe_relpath(const uint8_t *raw, size_t raw_len, uint8_t *out, size_t out_cap);
size_t   scurry_rs_etag_format(uint64_t size, uint64_t mtime_ns, uint8_t *out, size_t out_cap);
int32_t  scurry_rs_rate_limit_check(uint64_t *buckets, size_t bucket_count, uint64_t client_key, uint64_t now_ms, uint64_t window_ms, uint32_t max_requests);
intptr_t scurry_rs_match_route(const uint8_t *pat, size_t pat_len, const uint8_t *path, size_t path_len, size_t *param_starts, size_t *param_lens, size_t max_params);
int32_t  scurry_rs_validate_json_fast(const uint8_t *buf, size_t len);

/* Zig / Compat exports */
uint64_t scurry_zig_now_ms(void);
int32_t  scurry_zig_deadline_expired(uint64_t start_ms, uint64_t timeout_ms, uint64_t now_ms);
size_t   scurry_zig_align_up(size_t val, size_t align_val);
int32_t  scurry_zig_cache_policy(uint64_t age_ms, uint64_t ttl_ms, uint64_t swr_ms);
int32_t  scurry_zig_status_valid(int32_t code);
int64_t  scurry_zig_validate_content_length(const uint8_t *ptr, size_t len, size_t max_body);

typedef struct {
    const char *method;
    size_t method_len;
    const char *path;
    size_t path_len;
    const char *query;
    size_t query_len;
    const char *body;
    size_t body_len;
    const char *accept;
    size_t accept_len;
    const char *content_type;
    size_t content_type_len;
    size_t param_starts[8];
    size_t param_lens[8];
    size_t param_count;
    char *arena;
    size_t arena_cap;
    size_t arena_used;
    int32_t status;
    const char *res_type;
    const char *res_body;
    size_t res_len;
    uint32_t route_id;
    int32_t err_code;
} ScurryRequestCtx;

typedef int32_t (*ScurryRouteFn)(ScurryRequestCtx *ctx, void *user_data);

/* Noqeri @abi("C") bridge API */
uintptr_t scurry_nat_app_new(uint32_t workers, uint32_t max_body_bytes, uint32_t header_timeout_ms);
int32_t   scurry_nat_route_add(uintptr_t app_handle, const char *method, const char *pattern, uint32_t route_id, int32_t status, const char *content_type, const char *static_body, ScurryRouteFn fn, void *user_data);
int32_t   scurry_nat_use_cors(uintptr_t app_handle, const char *allow_origin);
int32_t   scurry_nat_use_rate_limit(uintptr_t app_handle, uint64_t window_ms, uint32_t max_requests);
int32_t   scurry_nat_use_static(uintptr_t app_handle, const char *mount_prefix, const char *root_dir, int32_t enable_etag, const char *cache_control);
int32_t   scurry_nat_use_json_guard(uintptr_t app_handle, uint32_t max_bytes);
int32_t   scurry_nat_use_request_id(uintptr_t app_handle, int32_t enabled);
int32_t   scurry_nat_listen(uintptr_t app_handle, const char *host, uint16_t port);
int32_t   scurry_nat_bound_port(uintptr_t app_handle);
uint64_t  scurry_nat_total_requests(uintptr_t app_handle);
void      scurry_nat_stop(uintptr_t app_handle);
void      scurry_nat_app_free(uintptr_t app_handle);

/* Shared Noqeri callback dispatch hook */
int32_t   scurry_nat_ctx_set_response(ScurryRequestCtx *ctx, int32_t status, const char *content_type, const char *body, size_t body_len);

#ifdef __cplusplus
}
#endif

#endif /* SCURRY_CORE_H */
