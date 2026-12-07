// SPDX-License-Identifier: MIT OR Apache-2.0
const c = @cImport({ @cDefine("_POSIX_C_SOURCE", "200809L"); @cInclude("time.h"); });
export fn tern_now_ms() u64 {
    var ts: c.struct_timespec = undefined;
    if (c.clock_gettime(c.CLOCK_MONOTONIC, &ts) != 0) return 0;
    return @as(u64, @intCast(ts.tv_sec)) *| 1000 +| @as(u64, @intCast(@divTrunc(ts.tv_nsec, 1000000)));
}
export fn tern_cache_class(now: u64, written: u64, ttl: u64, stale: u64) c_int {
    if (written == 0 or now < written) return 0;
    const age = now - written;
    if (age < ttl) return 1;
    if (age - ttl < stale) return 2;
    return 0;
}
test "cache deadlines" {
    const expect = @import("std").testing.expectEqual;
    try expect(@as(c_int,1), tern_cache_class(109,100,10,20));
    try expect(@as(c_int,2), tern_cache_class(110,100,10,20));
    try expect(@as(c_int,0), tern_cache_class(130,100,10,20));
    try expect(@as(c_int,0), tern_cache_class(99,100,10,20));
    try expect(@as(c_int,0), tern_cache_class(100,0,10,20));
}
