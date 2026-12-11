// SPDX-License-Identifier: MIT
const c = @cImport({
    @cDefine("_POSIX_C_SOURCE", "200809L");
    @cInclude("time.h");
});

pub export fn scurry_zig_now_ms() u64 {
    var ts: c.struct_timespec = undefined;
    if (c.clock_gettime(c.CLOCK_MONOTONIC, &ts) != 0) return 0;
    return @as(u64, @intCast(ts.tv_sec)) *| 1000 +| @as(u64, @intCast(@divTrunc(ts.tv_nsec, 1000000)));
}

pub export fn scurry_zig_deadline_expired(start_ms: u64, timeout_ms: u64, now_ms: u64) i32 {
    if (timeout_ms == 0 or start_ms == 0 or now_ms <= start_ms) return 0;
    return if (now_ms - start_ms >= timeout_ms) 1 else 0;
}

pub export fn scurry_zig_align_up(val: usize, align_val: usize) usize {
    if (align_val <= 1) return val;
    const mask = align_val - 1;
    if ((align_val & mask) == 0) {
        return (val +% mask) & ~mask;
    }
    const rem = val % align_val;
    return if (rem == 0) val else val +% (align_val - rem);
}

pub export fn scurry_zig_cache_policy(age_ms: u64, ttl_ms: u64, swr_ms: u64) i32 {
    if (age_ms < ttl_ms) return 1; // FRESH
    if (age_ms - ttl_ms < swr_ms) return 2; // STALE-WHILE-REVALIDATE
    return 0; // EXPIRED
}

pub export fn scurry_zig_status_valid(code: i32) i32 {
    return if (code >= 100 and code <= 599) 1 else 0;
}

pub export fn scurry_zig_validate_content_length(ptr: ?[*]const u8, len: usize, max_body: usize) i64 {
    const p = ptr orelse return -2;
    if (len == 0 or len > 20) return -2;
    var acc: u64 = 0;
    var i: usize = 0;
    while (i < len) : (i += 1) {
        const ch = p[i];
        if (ch < '0' or ch > '9') return -2;
        const next = acc *| 10 +| @as(u64, ch - '0');
        if (next > max_body) return -1;
        acc = next;
    }
    return @as(i64, @intCast(acc));
}
