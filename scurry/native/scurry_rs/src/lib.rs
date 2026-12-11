// SPDX-License-Identifier: MIT
#![no_std]

use core::panic::PanicInfo;
use core::slice;
use core::sync::atomic::{AtomicU64, Ordering};

#[cfg(not(test))]
#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    loop {
        core::hint::spin_loop();
    }
}

#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_eh_personality() {}

#[inline(always)]
fn has_zero_byte(x: u64) -> bool {
    x.wrapping_sub(0x0101_0101_0101_0101) & !x & 0x8080_8080_8080_8080 != 0
}

#[inline(always)]
unsafe fn find_byte_swar(bytes: &[u8], needle: u8) -> Option<usize> {
    let len = bytes.len();
    let ptr = bytes.as_ptr();
    let mut i = 0usize;
    let mask = (needle as u64).wrapping_mul(0x0101_0101_0101_0101);
    while i + 8 <= len {
        let word = (ptr.add(i) as *const u64).read_unaligned();
        let x = word ^ mask;
        let has = x.wrapping_sub(0x0101_0101_0101_0101) & !x & 0x8080_8080_8080_8080;
        if has != 0 {
            #[cfg(target_endian = "little")]
            {
                return Some(i + (has.trailing_zeros() >> 3) as usize);
            }
            #[cfg(not(target_endian = "little"))]
            {
                let mut j = 0usize;
                while j < 8 {
                    if *bytes.get_unchecked(i + j) == needle {
                        return Some(i + j);
                    }
                    j += 1;
                }
            }
        }
        i += 8;
    }
    while i < len {
        if *bytes.get_unchecked(i) == needle {
            return Some(i);
        }
        i += 1;
    }
    None
}

#[repr(C)]
pub struct ScurryReqLine {
    pub method: *const u8,
    pub method_len: usize,
    pub path: *const u8,
    pub path_len: usize,
    pub query: *const u8,
    pub query_len: usize,
    pub version: *const u8,
    pub version_len: usize,
    pub line_end: usize,
    pub version_minor: i32,
}

#[no_mangle]
pub unsafe extern "C" fn scurry_rs_find_byte(buf: *const u8, len: usize, needle: u8) -> isize {
    if buf.is_null() || len == 0 {
        return -1;
    }
    let bytes = slice::from_raw_parts(buf, len);
    match find_byte_swar(bytes, needle) {
        Some(pos) => pos as isize,
        None => -1,
    }
}

/// SWAR zero-alloc HTTP/1.x request-line parser returning method/path/query/version slices.
/// Returns 1 on success, -1 on invalid or incomplete request line.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_parse_req_line(
    buf: *const u8,
    len: usize,
    out: *mut ScurryReqLine,
) -> i32 {
    if buf.is_null() || out.is_null() || len < 14 {
        return -1;
    }
    let bytes = slice::from_raw_parts(buf, len);

    let line_end = match find_byte_swar(bytes, b'\r') {
        Some(pos) if pos >= 12 && pos + 1 < len && *bytes.get_unchecked(pos + 1) == b'\n' => pos,
        _ => return -1,
    };

    let line = &bytes[..line_end];
    let sp1 = match find_byte_swar(line, b' ') {
        Some(pos) if pos > 0 => pos,
        _ => return -1,
    };

    let tstart = sp1 + 1;
    let sp2_rel = match find_byte_swar(&line[tstart..], b' ') {
        Some(pos) if pos > 0 => pos,
        _ => return -1,
    };

    let tlen = sp2_rel;
    let target = &line[tstart..tstart + tlen];
    let (path_len, query_ptr, query_len) = match find_byte_swar(target, b'?') {
        Some(q) => (q, buf.add(tstart + q + 1), tlen - q - 1),
        None => (tlen, buf.add(tstart + tlen), 0usize),
    };

    let vstart = tstart + tlen + 1;
    let vlen = line_end - vstart;
    if vlen != 8 {
        return -1;
    }
    let ver_word = (buf.add(vstart) as *const u64).read_unaligned();
    const HTTP_1_1: u64 = u64::from_ne_bytes(*b"HTTP/1.1");
    const HTTP_1_0: u64 = u64::from_ne_bytes(*b"HTTP/1.0");
    let version_minor = if ver_word == HTTP_1_1 {
        1i32
    } else if ver_word == HTTP_1_0 {
        0i32
    } else {
        return -1;
    };

    let dst = &mut *out;
    dst.method = buf;
    dst.method_len = sp1;
    dst.path = buf.add(tstart);
    dst.path_len = path_len;
    dst.query = query_ptr;
    dst.query_len = query_len;
    dst.version = buf.add(vstart);
    dst.version_len = vlen;
    dst.line_end = line_end;
    dst.version_minor = version_minor;
    1
}

/// Scans for `\r\n\r\n` (0x0D0A0D0A) returning the offset right AFTER `\r\n\r\n`, or -1.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_find_crlfcrlf(buf: *const u8, len: usize) -> isize {
    if buf.is_null() || len < 4 {
        return -1;
    }
    let bytes = slice::from_raw_parts(buf, len);
    let mut i = 0usize;
    let cr_mask = 0x0D0D_0D0D_0D0D_0D0Du64;
    while i + 11 <= len {
        let word = (bytes.as_ptr().add(i) as *const u64).read_unaligned();
        if has_zero_byte(word ^ cr_mask) {
            let limit = i + 8;
            let mut j = i;
            while j < limit && j + 3 < len {
                if *bytes.get_unchecked(j) == b'\r'
                    && *bytes.get_unchecked(j + 1) == b'\n'
                    && *bytes.get_unchecked(j + 2) == b'\r'
                    && *bytes.get_unchecked(j + 3) == b'\n'
                {
                    return (j + 4) as isize;
                }
                j += 1;
            }
        }
        i += 8;
    }
    while i + 3 < len {
        if *bytes.get_unchecked(i) == b'\r'
            && *bytes.get_unchecked(i + 1) == b'\n'
            && *bytes.get_unchecked(i + 2) == b'\r'
            && *bytes.get_unchecked(i + 3) == b'\n'
        {
            return (i + 4) as isize;
        }
        i += 1;
    }
    -1
}

#[inline(always)]
fn hex_val(c: u8) -> i8 {
    match c {
        b'0'..=b'9' => (c - b'0') as i8,
        b'a'..=b'f' => (c - b'a' + 10) as i8,
        b'A'..=b'F' => (c - b'A' + 10) as i8,
        _ => -1,
    }
}

/// Zero-alloc URL percent decoder (`+` -> `' '` optionally, `%XX` -> byte).
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_url_decode(
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
    dst_cap: usize,
    plus_as_space: i32,
) -> isize {
    if src.is_null() || dst.is_null() {
        return -1;
    }
    let in_b = slice::from_raw_parts(src, src_len);
    let out_b = slice::from_raw_parts_mut(dst, dst_cap);
    let mut i = 0usize;
    let mut o = 0usize;
    while i < src_len {
        if o >= dst_cap {
            return -1;
        }
        let b = *in_b.get_unchecked(i);
        if b == b'%' {
            if i + 2 >= src_len {
                return -1;
            }
            let hi = hex_val(*in_b.get_unchecked(i + 1));
            let lo = hex_val(*in_b.get_unchecked(i + 2));
            if hi < 0 || lo < 0 {
                return -1;
            }
            let decoded = ((hi as u8) << 4) | (lo as u8);
            if decoded == 0 {
                return -1;
            }
            *out_b.get_unchecked_mut(o) = decoded;
            o += 1;
            i += 3;
        } else if plus_as_space != 0 && b == b'+' {
            *out_b.get_unchecked_mut(o) = b' ';
            o += 1;
            i += 1;
        } else {
            *out_b.get_unchecked_mut(o) = b;
            o += 1;
            i += 1;
        }
    }
    o as isize
}

/// Canonicalizes a URL request path into a safe relative filesystem path, rejecting `..`, `%2e`, `\\`, and `\0`.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_safe_relpath(
    raw: *const u8,
    raw_len: usize,
    out: *mut u8,
    out_cap: usize,
) -> isize {
    if raw.is_null() || out.is_null() || raw_len == 0 || out_cap < 16 {
        return -1;
    }
    let mut decoded_buf = [0u8; 2048];
    if raw_len > decoded_buf.len() {
        return -1;
    }
    let dec_len = scurry_rs_url_decode(raw, raw_len, decoded_buf.as_mut_ptr(), decoded_buf.len(), 0);
    if dec_len <= 0 {
        return -1;
    }
    let dec = &decoded_buf[..dec_len as usize];
    let out_b = slice::from_raw_parts_mut(out, out_cap);
    let mut o = 0usize;
    let mut i = 0usize;
    while i < dec.len() {
        let c = dec[i];
        if c == 0 || c == b'\\' {
            return -1;
        }
        if c == b'/' {
            i += 1;
            continue;
        }
        let seg_start = i;
        while i < dec.len() && dec[i] != b'/' {
            if dec[i] == 0 || dec[i] == b'\\' {
                return -1;
            }
            i += 1;
        }
        let seg = &dec[seg_start..i];
        if seg == b"." {
            continue;
        }
        if seg == b".." {
            return -1;
        }
        if o > 0 {
            if o >= out_cap {
                return -1;
            }
            out_b[o] = b'/';
            o += 1;
        }
        if o + seg.len() > out_cap {
            return -1;
        }
        let mut k = 0usize;
        while k < seg.len() {
            out_b[o + k] = seg[k];
            k += 1;
        }
        o += seg.len();
    }
    if o == 0 {
        // Root "/" maps to "index.html"
        let def = b"index.html";
        if def.len() > out_cap {
            return -1;
        }
        let mut k = 0usize;
        while k < def.len() {
            out_b[k] = def[k];
            k += 1;
        }
        return def.len() as isize;
    }
    o as isize
}

/// Fast FNV-1a weak ETag formatter (`"<size_hex>-<hash_hex>"`). Returns byte length.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_etag_format(
    size: u64,
    mtime_ns: u64,
    out: *mut u8,
    out_cap: usize,
) -> usize {
    if out.is_null() || out_cap < 24 {
        return 0;
    }
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    hash ^= size;
    hash = hash.wrapping_mul(0x1000_0000_01b3);
    hash ^= mtime_ns;
    hash = hash.wrapping_mul(0x1000_0000_01b3);
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let out_b = slice::from_raw_parts_mut(out, out_cap);
    let mut o = 0usize;
    out_b[o] = b'"';
    o += 1;
    let mut v = size;
    let mut tmp = [0u8; 16];
    let mut ti = 0usize;
    if v == 0 {
        tmp[0] = b'0';
        ti = 1;
    } else {
        while v > 0 {
            tmp[ti] = HEX[(v & 0xF) as usize];
            ti += 1;
            v >>= 4;
        }
    }
    while ti > 0 && o < out_cap - 1 {
        ti -= 1;
        out_b[o] = tmp[ti];
        o += 1;
    }
    if o < out_cap - 1 {
        out_b[o] = b'-';
        o += 1;
    }
    let mut shift = 60i32;
    while shift >= 0 && o < out_cap - 1 {
        out_b[o] = HEX[((hash >> shift) & 0xF) as usize];
        o += 1;
        shift -= 4;
    }
    if o < out_cap {
        out_b[o] = b'"';
        o += 1;
    }
    o
}

/// Lock-free fixed-bucket rate limiter table: each bucket packs `(window_start_ms: u44 | count: u20)`.
/// Returns 1 if allowed, 0 if rate-limited (`429`). Zero locks, zero allocations.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_rate_limit_check(
    buckets: *mut u64,
    bucket_count: usize,
    client_key: u64,
    now_ms: u64,
    window_ms: u64,
    max_requests: u32,
) -> i32 {
    if buckets.is_null() || bucket_count == 0 || max_requests == 0 || window_ms == 0 {
        return 1;
    }
    let mut h = client_key.wrapping_mul(0x9e37_79b9_7f4a_7c15);
    h ^= h >> 30;
    let idx = (h as usize) % bucket_count;
    let cell = &*(buckets.add(idx) as *const AtomicU64);
    let win_id = (now_ms / window_ms) & ((1u64 << 44) - 1);
    loop {
        let cur = cell.load(Ordering::Relaxed);
        let cur_win = cur >> 20;
        let cur_cnt = (cur & ((1u64 << 20) - 1)) as u32;
        if cur_win != win_id {
            let next = (win_id << 20) | 1u64;
            if cell
                .compare_exchange_weak(cur, next, Ordering::Relaxed, Ordering::Relaxed)
                .is_ok()
            {
                return 1;
            }
        } else {
            if cur_cnt >= max_requests {
                return 0;
            }
            let next = (win_id << 20) | ((cur_cnt + 1) as u64);
            if cell
                .compare_exchange_weak(cur, next, Ordering::Relaxed, Ordering::Relaxed)
                .is_ok()
            {
                return 1;
            }
        }
    }
}

/// Zero-alloc compressed Express route pattern matcher supporting static, `:param`, `{/:opt}`, `*wildcard`.
/// Returns param count (>= 0) on match, -1 on mismatch.
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_match_route(
    pat: *const u8,
    pat_len: usize,
    path: *const u8,
    path_len: usize,
    param_starts: *mut usize,
    param_lens: *mut usize,
    max_params: usize,
) -> isize {
    if pat.is_null() || path.is_null() {
        return -1;
    }
    let pb = slice::from_raw_parts(pat, pat_len);
    let sb = slice::from_raw_parts(path, path_len);
    let mut pi = 0usize;
    let mut si = 0usize;
    let mut pcnt = 0usize;

    while pi < pat_len {
        if pi + 4 <= pat_len && pb[pi] == b'{' && pb[pi + 1] == b'/' && pb[pi + 2] == b':' {
            // Optional segment {/:param}
            let mut end = pi + 3;
            while end < pat_len && pb[end] != b'}' {
                end += 1;
            }
            if end >= pat_len {
                return -1;
            }
            if si < path_len && sb[si] == b'/' {
                si += 1;
                let vstart = si;
                while si < path_len && sb[si] != b'/' {
                    si += 1;
                }
                if si > vstart && pcnt < max_params && !param_starts.is_null() && !param_lens.is_null() {
                    *param_starts.add(pcnt) = vstart;
                    *param_lens.add(pcnt) = si - vstart;
                    pcnt += 1;
                } else if si == vstart {
                    return -1;
                }
            }
            pi = end + 1;
            continue;
        }
        if pb[pi] == b'*' {
            if pcnt < max_params && !param_starts.is_null() && !param_lens.is_null() {
                *param_starts.add(pcnt) = si;
                *param_lens.add(pcnt) = path_len.saturating_sub(si);
                pcnt += 1;
            }
            return pcnt as isize;
        }
        if pb[pi] == b':' {
            while pi < pat_len && pb[pi] != b'/' {
                pi += 1;
            }
            if si >= path_len || sb[si] == b'/' {
                return -1;
            }
            let vstart = si;
            while si < path_len && sb[si] != b'/' {
                si += 1;
            }
            if pcnt < max_params && !param_starts.is_null() && !param_lens.is_null() {
                *param_starts.add(pcnt) = vstart;
                *param_lens.add(pcnt) = si - vstart;
                pcnt += 1;
            }
            continue;
        }
        if si >= path_len || pb[pi] != sb[si] {
            return -1;
        }
        pi += 1;
        si += 1;
    }

    if si == path_len {
        pcnt as isize
    } else if si + 1 == path_len && sb[si] == b'/' && !(pat_len == 1 && pb[0] == b'/') {
        // Optional trailing slash flexibility like Express non-strict routing
        pcnt as isize
    } else {
        -1
    }
}

/// Fast non-allocating JSON structural validator (accepts valid object `{...}` / array `[...]`).
#[no_mangle]
pub unsafe extern "C" fn scurry_rs_validate_json_fast(buf: *const u8, len: usize) -> i32 {
    if buf.is_null() || len == 0 {
        return 0;
    }
    let bytes = slice::from_raw_parts(buf, len);
    let mut i = 0usize;
    while i < len && bytes[i].is_ascii_whitespace() {
        i += 1;
    }
    if i >= len || (bytes[i] != b'{' && bytes[i] != b'[') {
        return 0;
    }
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    while i < len {
        let c = *bytes.get_unchecked(i);
        if in_str {
            if esc {
                esc = false;
            } else if c == b'\\' {
                esc = true;
            } else if c == b'"' {
                in_str = false;
            } else if c < 0x20 {
                return 0;
            }
        } else {
            match c {
                b'"' => in_str = true,
                b'{' | b'[' => {
                    depth += 1;
                    if depth > 128 {
                        return 0;
                    }
                }
                b'}' | b']' => {
                    depth -= 1;
                    if depth < 0 {
                        return 0;
                    }
                }
                _ => {}
            }
        }
        i += 1;
    }
    if depth == 0 && !in_str { 1 } else { 0 }
}
