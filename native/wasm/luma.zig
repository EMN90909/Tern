// SPDX-License-Identifier: MIT OR Apache-2.0
// Optional specialized image computation, not the DOM/router runtime.
// Packed RGB to integer BT.601 luma, with rounding.
export fn tern_luma(rgb: u32) u32 {
    const r = (rgb >> 16) & 255;
    const g = (rgb >> 8) & 255;
    const b = rgb & 255;
    return (299 * r + 587 * g + 114 * b + 500) / 1000;
}
