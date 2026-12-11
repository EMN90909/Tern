/* SPDX-License-Identifier: MIT
 * C11 ABI-identical fallback when the Zig compiler binary is absent on host.
 */
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <stdint.h>
#include <time.h>

uint64_t scurry_zig_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

int32_t scurry_zig_deadline_expired(uint64_t start_ms, uint64_t timeout_ms, uint64_t now_ms) {
    if (timeout_ms == 0 || start_ms == 0 || now_ms <= start_ms) return 0;
    return (now_ms - start_ms >= timeout_ms) ? 1 : 0;
}

size_t scurry_zig_align_up(size_t val, size_t align_val) {
    if (align_val <= 1) return val;
    size_t mask = align_val - 1;
    if ((align_val & mask) == 0) return (val + mask) & ~mask;
    size_t rem = val % align_val;
    return rem == 0 ? val : val + (align_val - rem);
}

int32_t scurry_zig_cache_policy(uint64_t age_ms, uint64_t ttl_ms, uint64_t swr_ms) {
    if (age_ms < ttl_ms) return 1;
    if (age_ms - ttl_ms < swr_ms) return 2;
    return 0;
}

int32_t scurry_zig_status_valid(int32_t code) {
    return (code >= 100 && code <= 599) ? 1 : 0;
}

int64_t scurry_zig_validate_content_length(const uint8_t *ptr, size_t len, size_t max_body) {
    if (!ptr || len == 0 || len > 20) return -2;
    uint64_t acc = 0;
    for (size_t i = 0; i < len; ++i) {
        uint8_t ch = ptr[i];
        if (ch < '0' || ch > '9') return -2;
        uint64_t next = acc * 10ULL + (uint64_t)(ch - '0');
        if (next > max_body) return -1;
        acc = next;
    }
    return (int64_t)acc;
}
