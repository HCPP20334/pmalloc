//! Pure-Rust port of `src/strfast.hpp`.
//!
//! ```
//! use strfast::{Pos, String};
//!
//! let mut s = String::new();
//! s += "hello";
//! s += b' ';
//! s.push_str("world");
//! assert_eq!(s, "hello world");
//!
//! let p = s.index_str(&String::from("world"));
//! assert_eq!(p, Pos::new(6, 11));
//! assert_eq!(s.mark(p), "hello [world]");
//! ```
//!
//! Covers the complete public surface of the C++ header:
//! - [`String`] (`str::string` / `str::string_fast`): SSO byte string with explicit
//!   capacity management, alias-safe appends and zero-filled `resize`;
//! - [`Pos`] (`str::pos`) and [`Color`] (`str::ct`, alias [`Ct`]);
//! - [`colors_on`], [`check_vt100`], [`String::push_color_rgba`], [`String::color_end`],
//!   [`String::mark`];
//! - [`String::index_str`] / [`String::index_bytes`] with the same semantics as
//!   `str::string::indexStr`.
//!
//! Differences from the C++ header:
//! - heap storage uses the Rust global allocator (`Vec<u8>`) instead of `pmalloc`;
//!   [`String::collect`] is therefore a no-op;
//! - the search is a safe 8-byte SWAR scan instead of AVX2/SSE2 intrinsics; results are
//!   identical, peak throughput may differ (no `unsafe` in the search path);
//! - `capacity()` is `Vec::capacity() - 1` and is always `>= len()`;
//! - safe Rust indexing is bounds checked (panic instead of UB like C++ `operator[]`);
//! - lengths `>= usize::MAX / 2` panic immediately; an actual OOM hits Rust's allocation
//!   error handler (abort by default) instead of throwing `std::bad_alloc`;
//! - the only `unsafe` code is the small `check_vt100` Win32 FFI shim on Windows.
//!
//! The C++ `str::string` is a fast string, not a protective type. This port keeps the
//! same byte-oriented semantics (contents need not be UTF-8); it only removes the
//! unchecked memory accesses.

use std::fmt;
use std::hash::{Hash, Hasher};
use std::ops::{AddAssign, Index, IndexMut};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;

/// Inline buffer size in bytes, including the trailing NUL.
///
/// 128 by default, 32 with the `sso-low` feature (C++ `SSO_LOW` / `STR_SSO_CAP`).
pub const SSO_CAP: usize = if cfg!(feature = "sso-low") { 32 } else { 128 };

/// Maximum string length stored inline (`SSO_CAP - 1`): 127 by default, 31 with `sso-low`.
pub const SSO_BUFFER: usize = SSO_CAP - 1;

/// Default highlight color used by [`String::mark`] (C++ `ct(255, 0, 130)`).
pub const MARK_COLOR: Color = Color {
    r: 255,
    g: 0,
    b: 130,
};

const COLOR_PREFIX: &[u8] = b"\x1b[38;2;255;255;255m\x1b[48;2;";
const RESET: &[u8] = b"\x1b[0m";

/// Result of a substring search (C++ `str::pos`).
///
/// `_f` is the start offset and `_e` is the exclusive end offset; both are `-1` when
/// nothing was found.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Pos {
    pub _f: i64,
    pub _e: i64,
}

impl Pos {
    #[inline]
    pub const fn new(f: i64, e: i64) -> Self {
        Self { _f: f, _e: e }
    }

    /// C++ `pos::get(i)`: returns `_f` for `i == 0`, `_e` otherwise.
    #[inline]
    pub const fn get(&self, i: usize) -> i64 {
        if i == 0 {
            self._f
        } else {
            self._e
        }
    }

    /// `true` if the position represents a match rather than `(-1, -1)`.
    #[inline]
    pub const fn is_found(&self) -> bool {
        self._f >= 0 && self._e >= 0
    }
}

/// RGB color (C++ `str::ct`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Color {
    pub r: u8,
    pub g: u8,
    pub b: u8,
}

/// C++ name alias for [`Color`].
pub type Ct = Color;

impl Color {
    #[inline]
    pub const fn new(r: u8, g: u8, b: u8) -> Self {
        Self { r, g, b }
    }
}

static COLORED_BUFFER: AtomicBool = AtomicBool::new(false);

/// C++ `str::is_colored_buffer`.
#[inline]
pub fn is_colored_buffer() -> bool {
    COLORED_BUFFER.load(Ordering::Relaxed)
}

/// Sets the C++ `str::is_colored_buffer` flag.
#[inline]
pub fn set_colored_buffer(on: bool) {
    COLORED_BUFFER.store(on, Ordering::Relaxed);
}

/// Checks whether the output handle supports VT100 sequences and enables VT processing
/// on Windows. The result is cached, like the function-local `static` in C++.
pub fn check_vt100() -> bool {
    static OK: OnceLock<bool> = OnceLock::new();
    *OK.get_or_init(enable_vt100)
}

#[cfg(not(windows))]
fn enable_vt100() -> bool {
    true
}

#[cfg(windows)]
fn enable_vt100() -> bool {
    use std::ffi::c_void;

    type Handle = *mut c_void;

    const STD_OUTPUT_HANDLE: u32 = (-11i32) as u32;
    const ENABLE_VIRTUAL_TERMINAL_PROCESSING: u32 = 0x0004;

    #[link(name = "kernel32")]
    unsafe extern "system" {
        #[allow(non_snake_case)]
        fn GetStdHandle(n_std_handle: u32) -> Handle;
        #[allow(non_snake_case)]
        fn GetConsoleMode(h_console_handle: Handle, lp_mode: *mut u32) -> i32;
        #[allow(non_snake_case)]
        fn SetConsoleMode(h_console_handle: Handle, dw_mode: u32) -> i32;
    }

    // SAFETY: plain Win32 console queries; `mode` is a valid out-pointer and the
    // handle value is only passed back to the console API.
    unsafe {
        let h = GetStdHandle(STD_OUTPUT_HANDLE);
        if h.is_null() || h as isize == -1 {
            return false;
        }
        let mut mode: u32 = 0;
        if GetConsoleMode(h, &mut mode) == 0 {
            return false;
        }
        SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0
    }
}

/// C++ `str::string::colors_on()`: colored buffer flag AND VT100 support.
#[inline]
pub fn colors_on() -> bool {
    is_colored_buffer() && check_vt100()
}

#[inline]
fn check_size(chars: usize) {
    if chars >= (usize::MAX >> 1) {
        panic!("strfast: string too large");
    }
}

fn write_u8(dst: &mut [u8], v: u8) -> usize {
    if v >= 100 {
        dst[0] = b'0' + v / 100;
        dst[1] = b'0' + (v / 10) % 10;
        dst[2] = b'0' + v % 10;
        3
    } else if v >= 10 {
        dst[0] = b'0' + v / 10;
        dst[1] = b'0' + v % 10;
        2
    } else {
        dst[0] = b'0' + v;
        1
    }
}

fn format_color_into(out: &mut [u8], c: Color) -> usize {
    out[..COLOR_PREFIX.len()].copy_from_slice(COLOR_PREFIX);
    let mut p = COLOR_PREFIX.len();
    p += write_u8(&mut out[p..], c.r);
    out[p] = b';';
    p += 1;
    p += write_u8(&mut out[p..], c.g);
    out[p] = b';';
    p += 1;
    p += write_u8(&mut out[p..], c.b);
    out[p] = b'm';
    p += 1;
    p
}

fn format_color(c: Color) -> ([u8; 64], usize) {
    let mut buf = [0u8; 64];
    let n = format_color_into(&mut buf, c);
    (buf, n)
}

/// Finds the first occurrence of `b` in `haystack`.
///
/// Portable safe SWAR: eight bytes per iteration, exact per-lane zero test, byte tail.
fn find_byte(haystack: &[u8], b: u8) -> Option<usize> {
    const LO: u64 = 0x7F7F_7F7F_7F7F_7F7F;
    const HI: u64 = 0x8080_8080_8080_8080;

    let pat = (b as u64).wrapping_mul(0x0101_0101_0101_0101);
    let mut i = 0;
    while i + 8 <= haystack.len() {
        let chunk = u64::from_le_bytes(haystack[i..i + 8].try_into().unwrap());
        let x = chunk ^ pat;
        // High bit of each lane is set iff the lane is non-zero.
        // `(x & 0x7f) + 0x7f` never carries into the next byte (max 0xfe).
        let non_zero = ((x & LO).wrapping_add(LO)) | x;
        let zero_mask = !non_zero & HI;
        if zero_mask != 0 {
            let bit = zero_mask.trailing_zeros() as usize;
            return Some(i + bit / 8);
        }
        i += 8;
    }
    for (j, &c) in haystack[i..].iter().enumerate() {
        if c == b {
            return Some(i + j);
        }
    }
    None
}

/// SSO byte string (C++ `str::string` / `str::string_fast`).
///
/// Inline storage holds up to [`SSO_BUFFER`] bytes plus a NUL terminator. Longer strings
/// live in a heap buffer whose length is always `len + 1` bytes, with the last byte NUL.
pub struct String {
    buf: [u8; SSO_CAP],
    heap: Vec<u8>,
    len: usize,
}

impl String {
    /// Empty inline string (C++ `string()`).
    pub const fn new() -> Self {
        Self {
            buf: [0; SSO_CAP],
            heap: Vec::new(),
            len: 0,
        }
    }

    /// C++ `string(const char*, size_t)` without the NUL requirement.
    pub fn from_bytes(bytes: &[u8]) -> Self {
        let mut s = Self::new();
        s.assign(bytes);
        s
    }

    /// C++ `string(size_t n, char c)`: `n` copies of byte `c`.
    pub fn with_fill(n: usize, c: u8) -> Self {
        check_size(n);
        let mut s = Self::new();
        if n > SSO_BUFFER {
            let mut v = Vec::with_capacity(n + 1);
            v.resize(n + 1, c);
            v[n] = 0;
            s.heap = v;
            s.len = n;
        } else {
            if n > 0 {
                s.buf[..n].fill(c);
            }
            s.buf[n] = 0;
            s.len = n;
        }
        s
    }

    /// Reserves capacity for at least `n` bytes (C++ `reserve`: no-op if `n <= capacity`).
    pub fn with_capacity(n: usize) -> Self {
        let mut s = Self::new();
        s.reserve(n);
        s
    }

    #[inline]
    pub fn len(&self) -> usize {
        self.len
    }

    /// C++ `size()`.
    #[inline]
    pub fn size(&self) -> usize {
        self.len
    }

    /// C++ `length()`.
    #[inline]
    pub fn length(&self) -> usize {
        self.len
    }

    #[inline]
    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// C++ `empty()`.
    #[inline]
    pub fn empty(&self) -> bool {
        self.len == 0
    }

    /// Usable byte capacity excluding the trailing NUL.
    ///
    /// Inline capacity is [`SSO_BUFFER`]; heap capacity is `Vec::capacity() - 1`.
    #[inline]
    pub fn capacity(&self) -> usize {
        if self.is_heap() {
            self.heap.capacity() - 1
        } else {
            SSO_BUFFER
        }
    }

    /// `true` when storage is on the heap (C++ `ptr != buf`).
    #[inline]
    pub fn is_heap(&self) -> bool {
        !self.heap.is_empty()
    }

    #[inline]
    pub fn as_bytes(&self) -> &[u8] {
        if self.is_heap() {
            &self.heap[..self.len]
        } else {
            &self.buf[..self.len]
        }
    }

    #[inline]
    pub fn as_bytes_mut(&mut self) -> &mut [u8] {
        if !self.heap.is_empty() {
            &mut self.heap[..self.len]
        } else {
            &mut self.buf[..self.len]
        }
    }

    /// Bytes plus the trailing NUL (C++ `c_str()` span).
    #[inline]
    pub fn as_bytes_with_nul(&self) -> &[u8] {
        if self.is_heap() {
            &self.heap
        } else {
            &self.buf[..self.len + 1]
        }
    }

    /// C++ `c_str()`: bytes including the trailing NUL.
    ///
    /// Returns a slice rather than `CStr` because `str::string` can contain embedded
    /// NUL bytes (`with_fill(n, 0)`, `resize`, `assign`); `CStr` cannot represent them.
    #[inline]
    pub fn c_str(&self) -> &[u8] {
        self.as_bytes_with_nul()
    }

    /// Alias for [`String::c_str`].
    #[inline]
    pub fn as_c_str(&self) -> &[u8] {
        self.as_bytes_with_nul()
    }

    /// Raw pointer to the first byte (NUL-terminated, valid until the next mutation).
    #[inline]
    pub fn as_ptr(&self) -> *const u8 {
        self.as_bytes().as_ptr()
    }

    /// UTF-8 view, if the bytes are valid UTF-8.
    pub fn as_str(&self) -> Result<&str, std::str::Utf8Error> {
        std::str::from_utf8(self.as_bytes())
    }

    /// Lossy UTF-8 view (never fails; invalid sequences become U+FFFD).
    pub fn to_string_lossy(&self) -> std::borrow::Cow<'_, str> {
        std::string::String::from_utf8_lossy(self.as_bytes())
    }

    /// C++ `string::assign(s, n)` / `operator=(const char*)`.
    ///
    /// If `bytes.len() <= capacity()`, the existing storage is reused (a heap string
    /// stays on the heap even for short input); otherwise a fresh block is allocated.
    pub fn assign(&mut self, bytes: &[u8]) -> &mut Self {
        let n = bytes.len();
        if n <= self.capacity() {
            if self.is_heap() {
                if self.heap.len() < n + 1 {
                    self.heap.resize(n + 1, 0);
                }
                self.heap[..n].copy_from_slice(bytes);
                self.heap[n] = 0;
                self.heap.truncate(n + 1);
            } else {
                self.buf[..n].copy_from_slice(bytes);
                self.buf[n] = 0;
            }
            self.len = n;
            return self;
        }
        check_size(n);
        let mut v = Vec::with_capacity(n + 1);
        v.extend_from_slice(bytes);
        v.push(0);
        self.heap = v;
        self.len = n;
        self
    }

    /// Assigns a Rust string slice.
    pub fn assign_str(&mut self, s: &str) -> &mut Self {
        self.assign(s.as_bytes())
    }

    /// Ensures capacity for at least `new_size` bytes.
    ///
    /// Mirrors C++ `allocate`: clamps to `len()`, moves a heap string back into the
    /// inline buffer when the result fits [`SSO_BUFFER`].
    pub fn allocate(&mut self, mut new_size: usize) {
        if new_size < self.len {
            new_size = self.len;
        }
        if new_size <= SSO_BUFFER {
            if self.is_heap() {
                let n = self.len + 1;
                self.buf[..n].copy_from_slice(&self.heap[..n]);
                self.heap = Vec::new();
            }
            return;
        }
        self.set_capacity(new_size);
    }

    /// C++ `reserve`: grows only when `n > capacity()`.
    pub fn reserve(&mut self, n: usize) {
        if n > self.capacity() {
            self.set_capacity(n);
        }
    }

    /// C++ `shrink_to_fit`: `allocate(len())`; may move a short heap string back inline.
    pub fn shrink_to_fit(&mut self) {
        self.allocate(self.len);
    }

    /// C++ `static void collect()`: asks pmalloc to collect. No-op in the pure Rust port.
    #[inline]
    pub fn collect() {}

    /// C++ `resize(n)`: grows with zero bytes / shrinks without reallocating when possible.
    pub fn resize(&mut self, n: usize) {
        let cap = self.capacity();
        if n > cap {
            let new_cap = n.max(cap.saturating_mul(2));
            check_size(new_cap);
            let mut v = vec![0u8; new_cap + 1];
            v[..self.len].copy_from_slice(self.as_bytes());
            v.truncate(n + 1);
            self.heap = v;
            self.len = n;
            return;
        }
        if n > self.len {
            if self.is_heap() {
                if self.heap.len() < n + 1 {
                    self.heap.resize(n + 1, 0);
                }
                self.heap[self.len..n].fill(0);
                self.heap[n] = 0;
            } else {
                self.buf[self.len..n].fill(0);
                self.buf[n] = 0;
            }
            self.len = n;
        } else {
            self.len = n;
            if self.is_heap() {
                self.heap[n] = 0;
                self.heap.truncate(n + 1);
            } else {
                self.buf[n] = 0;
            }
        }
    }

    /// C++ `clear()`: length becomes 0; heap storage is kept.
    pub fn clear(&mut self) {
        self.len = 0;
        if self.is_heap() {
            self.heap.truncate(1);
            self.heap[0] = 0;
        } else {
            self.buf[0] = 0;
        }
    }

    /// C++ `append(const char*, size_t)`.
    ///
    /// Safe Rust borrow rules make a self-aliasing slice impossible here; use
    /// [`String::push_self`] to mirror `s += s`.
    pub fn push_bytes(&mut self, bytes: &[u8]) -> &mut Self {
        if bytes.is_empty() {
            return self;
        }
        let l = self.len;
        let need = l
            .checked_add(bytes.len())
            .expect("strfast: string length overflow");
        if need > self.capacity() {
            self.grow(need);
        }
        if self.is_heap() {
            self.heap.truncate(l);
            self.heap.extend_from_slice(bytes);
            self.heap.push(0);
        } else {
            self.buf[l..l + bytes.len()].copy_from_slice(bytes);
            self.buf[need] = 0;
        }
        self.len = need;
        self
    }

    /// Alias for [`String::push_bytes`] (C++ `append`).
    pub fn append(&mut self, bytes: &[u8]) -> &mut Self {
        self.push_bytes(bytes)
    }

    /// Appends UTF-8 bytes of a Rust string slice.
    pub fn push_str(&mut self, s: &str) -> &mut Self {
        self.push_bytes(s.as_bytes())
    }

    /// Appends one byte. The byte is appended verbatim, not as UTF-8.
    pub fn push_byte(&mut self, c: u8) -> &mut Self {
        let l = self.len;
        if l == self.capacity() {
            self.grow(l + 1);
        }
        if self.is_heap() {
            self.heap[l] = c;
            self.heap.push(0);
        } else {
            self.buf[l] = c;
            self.buf[l + 1] = 0;
        }
        self.len = l + 1;
        self
    }

    /// Appends the whole string to itself (safe replacement for C++ `s += s`).
    pub fn push_self(&mut self) -> &mut Self {
        let n = self.len;
        if n == 0 {
            return self;
        }
        let need = n.checked_mul(2).expect("strfast: string length overflow");
        if need > self.capacity() {
            self.grow(need);
        }
        if self.is_heap() {
            self.heap.truncate(n);
            self.heap.extend_from_within(..n);
            self.heap.push(0);
        } else {
            self.buf.copy_within(0..n, n);
            self.buf[need] = 0;
        }
        self.len = need;
        self
    }

    /// C++ `string::indexStr`: first occurrence of `needle` in `self`.
    ///
    /// Returns `Pos(-1, -1)` if `needle` is empty or longer than `self`.
    pub fn index_str(&self, needle: &String) -> Pos {
        self.index_bytes(needle.as_bytes())
    }

    /// Like [`String::index_str`], for any byte slice.
    pub fn index_bytes(&self, needle: &[u8]) -> Pos {
        let haystack = self.as_bytes();
        let h_len = haystack.len();
        let n_len = needle.len();
        if n_len == 0 || n_len > h_len {
            return Pos::new(-1, -1);
        }

        let first = needle[0];
        if n_len == 1 {
            return match find_byte(haystack, first) {
                Some(m) => Pos::new(m as i64, m as i64 + 1),
                None => Pos::new(-1, -1),
            };
        }

        let last = needle[n_len - 1];
        let last_off = n_len - 1;
        let mid_len = n_len - 2;
        let candidates = h_len - n_len + 1;
        let mut search = 0;
        while search < candidates {
            let Some(rel) = find_byte(&haystack[search..candidates], first) else {
                break;
            };
            let m = search + rel;
            if haystack[m + last_off] == last
                && (mid_len == 0 || haystack[m + 1..m + 1 + mid_len] == needle[1..1 + mid_len])
            {
                return Pos::new(m as i64, (m + n_len) as i64);
            }
            search = m + 1;
        }
        Pos::new(-1, -1)
    }

    /// Convenience wrapper: [`String::index_bytes`] for a Rust string slice.
    pub fn index(&self, needle: &str) -> Pos {
        self.index_bytes(needle.as_bytes())
    }

    /// C++ `mark(pos)`: wraps `[p._f, p._e)` in `[` and `]` (plus ANSI colors when
    /// [`colors_on`] is true). Invalid positions return an unchanged copy.
    pub fn mark(&self, p: Pos) -> String {
        self.mark_impl(p, colors_on())
    }

    fn mark_impl(&self, p: Pos, colored: bool) -> String {
        let len = self.len;
        if p._f < 0 || p._e < 0 || (p._e as usize) > len || p._f > p._e {
            return self.clone();
        }

        let mut open = [0u8; 64];
        let mut close = [0u8; 64];
        let (open_len, close_len) = if colored {
            let clen = format_color_into(&mut open, MARK_COLOR);
            open[clen] = b'[';
            open[clen + 1..clen + 1 + RESET.len()].copy_from_slice(RESET);
            close[..clen].copy_from_slice(&open[..clen]);
            close[clen] = b']';
            close[clen + 1..clen + 1 + RESET.len()].copy_from_slice(RESET);
            (clen + 1 + RESET.len(), clen + 1 + RESET.len())
        } else {
            open[0] = b'[';
            close[0] = b']';
            (1, 1)
        };

        let f = p._f as usize;
        let e = p._e as usize;
        let total = len
            .checked_add(open_len)
            .and_then(|v| v.checked_add(close_len))
            .expect("strfast: string length overflow");

        let mut r = String::new();
        r.reserve(total);
        let bytes = self.as_bytes();
        r.push_bytes(&bytes[..f]);
        r.push_bytes(&open[..open_len]);
        r.push_bytes(&bytes[f..e]);
        r.push_bytes(&close[..close_len]);
        r.push_bytes(&bytes[e..]);
        debug_assert_eq!(r.len(), total);
        r
    }

    /// C++ `push_color_rgba(ct)`: ANSI foreground/background sequence, or an empty
    /// string when [`colors_on`] is false.
    pub fn push_color_rgba(c: Color) -> String {
        Self::push_color_rgba_impl(c, colors_on())
    }

    fn push_color_rgba_impl(c: Color, colored: bool) -> String {
        if !colored {
            return String::new();
        }
        let (buf, n) = format_color(c);
        String::from_bytes(&buf[..n])
    }

    /// C++ `colorEnd()`: reset sequence when [`colors_on`] is true, else empty.
    pub fn color_end() -> String {
        Self::color_end_impl(colors_on())
    }

    fn color_end_impl(colored: bool) -> String {
        if colored {
            String::from_bytes(RESET)
        } else {
            String::new()
        }
    }

    fn set_capacity(&mut self, want: usize) {
        check_size(want);
        if self.is_heap() {
            let need = want + 1;
            if need > self.heap.capacity() {
                self.heap.reserve_exact(need - self.heap.len());
            } else if need < self.heap.capacity() {
                self.heap.shrink_to(need);
            }
        } else {
            if want <= SSO_BUFFER {
                return;
            }
            let mut v = Vec::with_capacity(want + 1);
            v.extend_from_slice(&self.buf[..self.len]);
            v.push(0);
            self.heap = v;
        }
    }

    fn grow(&mut self, need: usize) {
        let want = need.max(self.capacity().saturating_mul(2));
        self.set_capacity(want);
    }
}

impl Default for String {
    fn default() -> Self {
        Self::new()
    }
}

impl std::str::FromStr for String {
    type Err = std::convert::Infallible;

    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Ok(Self::from_bytes(s.as_bytes()))
    }
}

impl Clone for String {
    fn clone(&self) -> Self {
        let mut c = Self::new();
        c.assign(self.as_bytes());
        c
    }
}

impl PartialEq for String {
    fn eq(&self, other: &Self) -> bool {
        self.as_bytes() == other.as_bytes()
    }
}

impl Eq for String {}

impl PartialEq<str> for String {
    fn eq(&self, other: &str) -> bool {
        self.as_bytes() == other.as_bytes()
    }
}

impl PartialEq<&str> for String {
    fn eq(&self, other: &&str) -> bool {
        self.as_bytes() == other.as_bytes()
    }
}

impl PartialEq<[u8]> for String {
    fn eq(&self, other: &[u8]) -> bool {
        self.as_bytes() == other
    }
}

impl PartialEq<&[u8]> for String {
    fn eq(&self, other: &&[u8]) -> bool {
        self.as_bytes() == *other
    }
}

impl PartialEq<&String> for String {
    fn eq(&self, other: &&String) -> bool {
        self.as_bytes() == other.as_bytes()
    }
}

impl Hash for String {
    fn hash<H: Hasher>(&self, state: &mut H) {
        self.as_bytes().hash(state);
    }
}

impl AsRef<[u8]> for String {
    fn as_ref(&self) -> &[u8] {
        self.as_bytes()
    }
}

impl From<&str> for String {
    fn from(s: &str) -> Self {
        Self::from_bytes(s.as_bytes())
    }
}

impl From<&[u8]> for String {
    fn from(s: &[u8]) -> Self {
        Self::from_bytes(s)
    }
}

impl From<Vec<u8>> for String {
    fn from(v: Vec<u8>) -> Self {
        Self::from_bytes(&v)
    }
}

impl From<std::string::String> for String {
    fn from(s: std::string::String) -> Self {
        Self::from_bytes(s.as_bytes())
    }
}

impl fmt::Debug for String {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "String({:?})",
            std::string::String::from_utf8_lossy(self.as_bytes())
        )
    }
}

impl Index<usize> for String {
    type Output = u8;

    fn index(&self, index: usize) -> &Self::Output {
        &self.as_bytes()[index]
    }
}

impl IndexMut<usize> for String {
    fn index_mut(&mut self, index: usize) -> &mut Self::Output {
        &mut self.as_bytes_mut()[index]
    }
}

impl AddAssign<&str> for String {
    fn add_assign(&mut self, rhs: &str) {
        self.push_str(rhs);
    }
}

impl AddAssign<&String> for String {
    fn add_assign(&mut self, rhs: &String) {
        self.push_bytes(rhs.as_bytes());
    }
}

impl AddAssign<&[u8]> for String {
    fn add_assign(&mut self, rhs: &[u8]) {
        self.push_bytes(rhs);
    }
}

impl AddAssign<u8> for String {
    fn add_assign(&mut self, rhs: u8) {
        self.push_byte(rhs);
    }
}

/// C++ alias `str::string_fast`.
pub type StringFast = String;

#[cfg(test)]
mod tests {
    use super::*;

    fn naive_index(haystack: &[u8], needle: &[u8]) -> Pos {
        if needle.is_empty() || needle.len() > haystack.len() {
            return Pos::new(-1, -1);
        }
        if needle.len() == 1 {
            return match haystack.iter().position(|&b| b == needle[0]) {
                Some(i) => Pos::new(i as i64, i as i64 + 1),
                None => Pos::new(-1, -1),
            };
        }
        for i in 0..=haystack.len() - needle.len() {
            if &haystack[i..i + needle.len()] == needle {
                return Pos::new(i as i64, (i + needle.len()) as i64);
            }
        }
        Pos::new(-1, -1)
    }

    fn assert_invariants(s: &String) {
        assert!(s.capacity() >= s.len());
        assert_eq!(s.as_bytes_with_nul().len(), s.len() + 1);
        assert_eq!(*s.as_bytes_with_nul().last().unwrap(), 0);
        assert_eq!(s.c_str().len(), s.len() + 1);
        assert_eq!(s.as_c_str(), s.as_bytes_with_nul());
        if s.is_heap() {
            assert!(s.heap.len() == s.len() + 1);
            assert!(s.heap.capacity() > s.len());
            assert_eq!(s.capacity(), s.heap.capacity() - 1);
        } else {
            assert_eq!(s.heap.len(), 0);
            assert_eq!(s.heap.capacity(), 0);
            assert!(s.len() <= SSO_BUFFER);
            assert_eq!(s.capacity(), SSO_BUFFER);
            assert_eq!(s.buf[s.len()], 0);
        }
    }

    struct Rng(u64);

    impl Rng {
        fn next(&mut self) -> u64 {
            let mut x = self.0;
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            self.0 = x;
            x
        }

        fn below(&mut self, n: usize) -> usize {
            if n == 0 {
                0
            } else {
                (self.next() % n as u64) as usize
            }
        }
    }

    #[test]
    fn pos_and_color_basics() {
        let p = Pos::new(3, 7);
        assert_eq!(p._f, 3);
        assert_eq!(p._e, 7);
        assert_eq!(p.get(0), 3);
        assert_eq!(p.get(1), 7);
        assert_eq!(p.get(2), 7);
        assert!(p.is_found());
        assert!(!Pos::new(-1, -1).is_found());
        let d = Pos::default();
        assert_eq!((d._f, d._e), (0, 0));

        let c = Color::new(1, 2, 3);
        assert_eq!((c.r, c.g, c.b), (1, 2, 3));
        let d = Color::default();
        assert_eq!((d.r, d.g, d.b), (0, 0, 0));
        let alias: Ct = c;
        assert_eq!(alias, c);
    }

    #[test]
    fn default_is_empty_inline() {
        let s = String::new();
        assert_eq!(s.len(), 0);
        assert_eq!(s.size(), 0);
        assert_eq!(s.length(), 0);
        assert!(s.is_empty());
        assert!(s.empty());
        assert!(!s.is_heap());
        assert_eq!(s.capacity(), SSO_BUFFER);
        assert_eq!(s.as_bytes(), b"");
        assert_eq!(s.as_bytes_with_nul(), &[0]);
        assert_eq!(s.c_str(), &[0]);
        assert_eq!(String::default(), s);
        assert_invariants(&s);
    }

    #[test]
    fn sso_boundary() {
        let inline = vec![b'a'; SSO_BUFFER];
        let s = String::from_bytes(&inline);
        assert!(!s.is_heap());
        assert_eq!(s.len(), SSO_BUFFER);
        assert_eq!(s.capacity(), SSO_BUFFER);
        assert_eq!(s.as_bytes(), inline.as_slice());
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);

        let heap_bytes = vec![b'b'; SSO_BUFFER + 1];
        let s = String::from_bytes(&heap_bytes);
        assert!(s.is_heap());
        assert_eq!(s.len(), SSO_BUFFER + 1);
        assert!(s.capacity() >= s.len());
        assert_eq!(s.as_bytes(), heap_bytes.as_slice());
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);
    }

    #[test]
    fn from_str_and_accessors() {
        let s = String::from("hello");
        assert_eq!(s, "hello");
        assert_eq!(s, *"hello");
        assert_eq!(s.as_bytes(), b"hello");
        assert_eq!(s.c_str(), b"hello\0");
        assert_eq!(s.as_c_str(), b"hello\0");
        assert_eq!(s.as_str(), Ok("hello"));
        assert!(!s.as_ptr().is_null());
        assert_eq!(s[0], b'h');
        assert_eq!(s[4], b'o');
        assert_eq!(s.to_string_lossy(), "hello");
        assert!(!s.is_heap());
        assert_invariants(&s);

        let mut m = String::from("abc");
        m[1] = b'Z';
        assert_eq!(m, "aZc");
        m.as_bytes_mut()[2] = b'!';
        assert_eq!(m.as_bytes(), b"aZ!");
        assert_eq!(m.as_bytes_with_nul(), b"aZ!\0");
        assert_invariants(&m);

        let from_slice = String::from(&b"bytes"[..]);
        assert_eq!(from_slice, "bytes");
        let from_vec = String::from(vec![b'v', b'e', b'c']);
        assert_eq!(from_vec, "vec");
        let from_std = String::from(std::string::String::from("std"));
        assert_eq!(from_std, "std");
        let as_ref: &[u8] = from_std.as_ref();
        assert_eq!(as_ref, b"std");
    }

    #[test]
    fn non_utf8_bytes_are_kept_verbatim() {
        let raw = [0xff, 0x00, 0x80, b'a'];
        let s = String::from_bytes(&raw);
        assert_eq!(s.as_bytes(), raw);
        assert_eq!(&s.as_bytes_with_nul()[..4], &raw);
        assert_eq!(s.as_bytes_with_nul()[4], 0);
        assert!(s.as_str().is_err());
        assert_eq!(s.to_string_lossy(), "\u{fffd}\0\u{fffd}a");
        assert_invariants(&s);
    }

    #[test]
    fn with_fill_sso_and_heap() {
        let s = String::with_fill(0, b'x');
        assert!(!s.is_heap());
        assert!(s.is_empty());
        assert_eq!(s.as_bytes_with_nul(), &[0]);
        assert_invariants(&s);

        let s = String::with_fill(5, b'x');
        assert!(!s.is_heap());
        assert_eq!(s.as_bytes(), b"xxxxx");
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);

        let s = String::with_fill(SSO_BUFFER, b'y');
        assert!(!s.is_heap());
        assert_eq!(s.len(), SSO_BUFFER);
        assert!(s.as_bytes().iter().all(|&b| b == b'y'));
        assert_eq!(s.capacity(), SSO_BUFFER);
        assert_invariants(&s);

        let s = String::with_fill(SSO_BUFFER + 1, b'z');
        assert!(s.is_heap());
        assert_eq!(s.len(), SSO_BUFFER + 1);
        assert!(s.capacity() >= s.len());
        assert!(s.as_bytes().iter().all(|&b| b == b'z'));
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);

        let s = String::with_fill(SSO_BUFFER + 10, 0);
        assert!(s.is_heap());
        assert_eq!(s.len(), SSO_BUFFER + 10);
        assert!(s.as_bytes().iter().all(|&b| b == 0));
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);
    }

    #[test]
    #[should_panic(expected = "string too large")]
    fn with_fill_too_large_panics() {
        let _ = String::with_fill(usize::MAX >> 1, b'a');
    }

    #[test]
    #[should_panic(expected = "string too large")]
    fn reserve_too_large_panics() {
        let mut s = String::new();
        s.reserve(usize::MAX >> 1);
    }

    #[test]
    fn append_and_grow() {
        let mut s = String::new();
        s += "hello";
        s += b' ';
        s.push_str("world");
        s += &String::from("!");
        assert_eq!(s, "hello world!");
        assert!(!s.is_heap());
        assert_invariants(&s);

        // Empty appends are no-ops.
        let before = s.clone();
        s.push_bytes(b"");
        s.push_str("");
        assert_eq!(s, before);
        assert_invariants(&s);

        // Grow exactly at the SSO boundary: C++ grow() picks max(need, cap*2).
        let mut g = String::with_fill(SSO_BUFFER, b'a');
        assert!(!g.is_heap());
        g.push_byte(b'b');
        assert!(g.is_heap());
        assert_eq!(g.len(), SSO_BUFFER + 1);
        assert_eq!(&g.as_bytes()[..SSO_BUFFER], &vec![b'a'; SSO_BUFFER][..]);
        assert_eq!(g[SSO_BUFFER], b'b');
        assert!(g.capacity() >= SSO_BUFFER * 2);
        assert_eq!(g.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&g);

        // Repeated growth far past SSO.
        let mut big = String::new();
        let chunk = vec![b'q'; 300];
        for i in 0..20u8 {
            big.push_bytes(&chunk);
            big.push_byte(b'0' + i);
        }
        assert_eq!(big.len(), 20 * 301);
        assert!(big.capacity() >= big.len());
        assert!(big.as_bytes()[..300].iter().all(|&b| b == b'q'));
        assert_eq!(big[300], b'0');
        assert_eq!(big[big.len() - 1], b'0' + 19);
        assert_invariants(&big);

        // AddAssign<&[u8]>.
        let mut v = String::new();
        v += &b"abc"[..];
        assert_eq!(v, "abc");
        assert_invariants(&v);
    }

    #[test]
    fn push_self_alias_safety() {
        let mut s = String::from("ab");
        s.push_self();
        assert_eq!(s, "abab");
        assert!(!s.is_heap());
        s.push_self();
        assert_eq!(s, "abababab");
        assert_invariants(&s);

        let mut empty = String::new();
        empty.push_self();
        assert!(empty.is_empty());
        assert_invariants(&empty);

        let mut h = String::with_fill(200, b'q');
        assert!(h.is_heap());
        h.push_self();
        assert!(h.is_heap());
        assert_eq!(h.len(), 400);
        assert!(h.as_bytes().iter().all(|&b| b == b'q'));
        assert!(h.capacity() >= 400);
        assert_invariants(&h);

        // Heap string that was shortened below SSO: still heap, must append correctly.
        let heap_bytes = vec![b'x'; SSO_BUFFER + 5];
        let mut short_heap = String::from_bytes(&heap_bytes);
        assert!(short_heap.is_heap());
        short_heap.assign(b"xy");
        assert!(short_heap.is_heap());
        short_heap.push_self();
        assert_eq!(short_heap, "xyxy");
        assert!(short_heap.is_heap());
        assert_invariants(&short_heap);
    }

    #[test]
    fn assign_reuses_or_allocates() {
        let mut s = String::new();
        s.assign(b"abc");
        assert!(!s.is_heap());
        assert_eq!(s, "abc");
        s.assign(b"abcdef");
        assert!(!s.is_heap());
        assert_eq!(s, "abcdef");
        assert_invariants(&s);

        let big = vec![b'x'; SSO_BUFFER + 10];
        s.assign(&big);
        assert!(s.is_heap());
        assert_eq!(s.len(), big.len());
        assert!(s.capacity() >= big.len());
        assert_eq!(s.as_bytes(), big.as_slice());
        assert_invariants(&s);

        // Shorter assign on a heap string keeps the heap allocation (C++ behaviour).
        let old_cap = s.capacity();
        s.assign(b"short");
        assert!(s.is_heap());
        assert_eq!(s, "short");
        assert_eq!(s.capacity(), old_cap);
        assert_invariants(&s);

        s.assign(b"");
        assert!(s.is_heap());
        assert!(s.is_empty());
        assert_eq!(s.as_bytes_with_nul(), &[0]);
        assert_eq!(s.capacity(), old_cap);
        assert_invariants(&s);

        s.shrink_to_fit();
        assert!(!s.is_heap());
        assert_eq!(s.capacity(), SSO_BUFFER);
        assert_invariants(&s);

        // Self-assignment via clone and assign_str.
        let mut t = String::from("hello");
        let copy = t.clone();
        t.assign(copy.as_bytes());
        assert_eq!(t, "hello");
        t.assign_str("bye");
        assert_eq!(t, "bye");
        assert_invariants(&t);
    }

    #[test]
    fn reserve_allocate_shrink() {
        let mut s = String::new();
        assert_eq!(s.capacity(), SSO_BUFFER);
        s.reserve(SSO_BUFFER);
        assert!(!s.is_heap());
        assert_eq!(s.capacity(), SSO_BUFFER);
        s.reserve(SSO_BUFFER + 1);
        assert!(s.is_heap());
        assert!(s.capacity() > SSO_BUFFER);
        assert!(s.is_empty());
        assert_invariants(&s);

        s.push_str("hi");
        assert!(s.is_heap());
        assert_eq!(s, "hi");
        let cap_before = s.capacity();
        s.reserve(cap_before);
        assert_eq!(s.capacity(), cap_before);
        assert_eq!(s, "hi");
        s.reserve(cap_before + 100);
        assert!(s.capacity() >= cap_before + 100);
        assert_eq!(s, "hi");
        assert_invariants(&s);

        // allocate() below SSO moves heap storage back inline.
        s.allocate(SSO_BUFFER);
        assert!(!s.is_heap());
        assert_eq!(s.capacity(), SSO_BUFFER);
        assert_eq!(s, "hi");
        assert_invariants(&s);

        // allocate() above SSO moves inline storage to heap.
        s.allocate(300);
        assert!(s.is_heap());
        assert!(s.capacity() >= 300);
        assert_eq!(s, "hi");
        assert_invariants(&s);

        // allocate() clamps to len when new_size < len.
        let mut h = String::with_fill(200, b'q');
        assert!(h.is_heap());
        h.allocate(50);
        assert!(h.is_heap());
        assert_eq!(h.len(), 200);
        assert!(h.as_bytes().iter().all(|&b| b == b'q'));
        assert!(h.capacity() >= 200);
        assert_invariants(&h);
        h.shrink_to_fit();
        assert!(h.is_heap());
        assert!(h.capacity() >= 200);
        assert_eq!(h.len(), 200);
        assert_invariants(&h);

        // with_capacity mirrors reserve.
        let w = String::with_capacity(SSO_BUFFER);
        assert!(!w.is_heap());
        assert_eq!(w.capacity(), SSO_BUFFER);
        let w = String::with_capacity(SSO_BUFFER + 50);
        assert!(w.is_heap());
        assert!(w.capacity() >= SSO_BUFFER + 50);
        assert!(w.is_empty());
        assert_invariants(&w);

        // Empty heap string returns inline on allocate(0).
        let mut e = String::new();
        e.allocate(0);
        assert!(!e.is_heap());
        e.allocate(1000);
        assert!(e.is_heap());
        assert_eq!(e.len(), 0);
        assert!(e.capacity() >= 1000);
        assert_eq!(e.as_bytes_with_nul(), &[0]);
        e.allocate(0);
        assert!(!e.is_heap());
        assert_eq!(e.capacity(), SSO_BUFFER);
        assert_invariants(&e);
    }

    #[test]
    fn resize_zero_fill_and_shrink() {
        let mut s = String::new();
        s.resize(5);
        assert!(!s.is_heap());
        assert_eq!(s.as_bytes(), &[0, 0, 0, 0, 0]);
        s.as_bytes_mut()[1] = b'a';
        s.resize(3);
        assert_eq!(s.as_bytes(), &[0, b'a', 0]);
        s.resize(4);
        assert_eq!(s.as_bytes(), &[0, b'a', 0, 0]);
        assert_eq!(s.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&s);

        // Grow across SSO: heap, old bytes preserved, new tail zeroed.
        let mut h = String::from("hello");
        let target = SSO_BUFFER + 20;
        h.resize(target);
        assert!(h.is_heap());
        assert_eq!(h.len(), target);
        assert!(h.capacity() >= target);
        assert_eq!(&h.as_bytes()[..5], b"hello");
        assert!(h.as_bytes()[5..].iter().all(|&b| b == 0));
        assert_eq!(h.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&h);

        // Shrink: bytes beyond new len are gone, regrow zero-fills.
        h.resize(3);
        assert_eq!(h, "hel");
        assert!(h.is_heap());
        assert_eq!(h.as_bytes_with_nul().last(), Some(&0));
        h.resize(10);
        assert_eq!(h.as_bytes(), b"hel\0\0\0\0\0\0\0");
        assert_invariants(&h);

        // Grow beyond current heap capacity.
        let cap_now = h.capacity();
        let target = cap_now + 50;
        h.resize(target);
        assert!(h.capacity() >= target);
        assert_eq!(&h.as_bytes()[..3], b"hel");
        assert!(h.as_bytes()[3..].iter().all(|&b| b == 0));
        assert_eq!(h.as_bytes_with_nul().last(), Some(&0));
        assert_invariants(&h);

        h.resize(0);
        assert!(h.is_empty());
        assert_eq!(h.as_bytes_with_nul(), &[0]);
        assert!(h.is_heap());
        assert_invariants(&h);
    }

    #[test]
    fn clear_keeps_heap_storage() {
        let mut s = String::from("inline");
        s.clear();
        assert!(s.is_empty());
        assert!(!s.is_heap());
        assert_eq!(s.as_bytes_with_nul(), &[0]);
        assert_invariants(&s);
        s.push_str("again");
        assert_eq!(s, "again");
        assert_invariants(&s);

        let mut h = String::with_fill(300, b'h');
        let cap = h.capacity();
        h.clear();
        assert!(h.is_empty());
        assert!(h.is_heap());
        assert_eq!(h.capacity(), cap);
        assert_eq!(h.as_bytes_with_nul(), &[0]);
        assert_invariants(&h);
        h.push_str("reuse");
        assert_eq!(h, "reuse");
        assert_eq!(h.capacity(), cap);
        assert_invariants(&h);
    }

    #[test]
    fn number_formatting() {
        for (v, exp) in [
            (0u8, "0"),
            (1, "1"),
            (9, "9"),
            (10, "10"),
            (42, "42"),
            (99, "99"),
            (100, "100"),
            (101, "101"),
            (123, "123"),
            (255, "255"),
        ] {
            let mut buf = [0u8; 8];
            let n = write_u8(&mut buf, v);
            assert_eq!(&buf[..n], exp.as_bytes(), "v={v}");
        }
    }

    #[test]
    fn color_codes() {
        let (buf, n) = format_color(Color::new(255, 0, 130));
        assert_eq!(&buf[..n], b"\x1b[38;2;255;255;255m\x1b[48;2;255;0;130m");

        let (buf, n) = format_color(Color::new(0, 10, 255));
        assert_eq!(&buf[..n], b"\x1b[38;2;255;255;255m\x1b[48;2;0;10;255m");

        let s = String::push_color_rgba_impl(Color::new(1, 2, 3), true);
        assert_eq!(s.as_bytes(), b"\x1b[38;2;255;255;255m\x1b[48;2;1;2;3m");
        // 38-byte sequence fits SSO only with the default 127-byte buffer.
        assert_eq!(s.is_heap(), s.len() > SSO_BUFFER);
        if s.is_heap() {
            assert!(s.capacity() >= s.len());
        } else {
            assert_eq!(s.capacity(), SSO_BUFFER);
        }
        assert!(String::push_color_rgba_impl(Color::new(1, 2, 3), false).is_empty());

        let end = String::color_end_impl(true);
        assert_eq!(end.as_bytes(), b"\x1b[0m");
        assert_eq!(end.len(), 4);
        assert!(!end.is_heap());
        assert!(String::color_end_impl(false).is_empty());
    }

    #[test]
    fn mark_uncolored_and_validation() {
        let s = String::from("hello world");
        assert_eq!(s.mark_impl(Pos::new(0, 5), false), "[hello] world");
        assert_eq!(s.mark_impl(Pos::new(6, 11), false), "hello [world]");
        assert_eq!(s.mark_impl(Pos::new(5, 5), false), "hello[] world");
        assert_eq!(s.mark_impl(Pos::new(0, 0), false), "[]hello world");
        assert_eq!(s.mark_impl(Pos::new(11, 11), false), "hello world[]");
        assert_eq!(s.mark_impl(Pos::new(0, 11), false), "[hello world]");
        assert_eq!(s.mark_impl(Pos::new(2, 4), false), "he[ll]o world");
        assert_invariants(&s.mark_impl(Pos::new(2, 4), false));

        for p in [
            Pos::new(-1, 2),
            Pos::new(0, -1),
            Pos::new(0, 12),
            Pos::new(5, 12),
            Pos::new(12, 12),
            Pos::new(6, 5),
            Pos::new(-2, -1),
        ] {
            assert_eq!(s.mark_impl(p, false), s, "invalid pos {p:?}");
        }

        let e = String::new();
        assert_eq!(e.mark_impl(Pos::new(0, 0), false), "[]");
        assert_eq!(e.mark_impl(Pos::new(0, 1), false), "");
        assert_eq!(e.mark_impl(Pos::new(-1, 0), false), "");

        // Byte-based positions on multi-byte UTF-8.
        let u = String::from("ёж");
        assert_eq!(u.mark_impl(Pos::new(0, 2), false), "[ё]ж");
        assert_eq!(u.mark_impl(Pos::new(2, 4), false), "ё[ж]");

        // Long input pushes the result to the heap.
        let long = String::with_fill(300, b'x');
        let marked = long.mark_impl(Pos::new(10, 20), false);
        assert!(marked.is_heap());
        assert_eq!(marked.len(), 302);
        assert_eq!(marked[10], b'[');
        assert_eq!(marked[21], b']');
        assert_eq!(&marked.as_bytes()[11..21], &[b'x'; 10]);
        assert_eq!(&marked.as_bytes()[22..], &vec![b'x'; 280][..]);
        assert_invariants(&marked);
    }

    #[test]
    fn mark_colored() {
        let s = String::from("hello world");
        let got = s.mark_impl(Pos::new(0, 5), true);

        let (cbuf, clen) = format_color(MARK_COLOR);
        let color = &cbuf[..clen];
        let mut expected = Vec::new();
        expected.extend_from_slice(color);
        expected.push(b'[');
        expected.extend_from_slice(RESET);
        expected.extend_from_slice(b"hello");
        expected.extend_from_slice(color);
        expected.push(b']');
        expected.extend_from_slice(RESET);
        expected.extend_from_slice(b" world");

        assert_eq!(got.as_bytes(), expected.as_slice());
        assert_eq!(got.as_bytes_with_nul().last(), Some(&0));
        assert!(got.len() > s.len());
        assert_invariants(&got);
    }

    #[test]
    fn index_basic() {
        let hay = String::from("hello world");
        let find = |n: &str| hay.index_bytes(n.as_bytes());

        assert_eq!(find(""), Pos::new(-1, -1));
        assert_eq!(find("hello world!"), Pos::new(-1, -1));
        assert_eq!(find("h"), Pos::new(0, 1));
        assert_eq!(find("o"), Pos::new(4, 5));
        assert_eq!(find("d"), Pos::new(10, 11));
        assert_eq!(find("z"), Pos::new(-1, -1));
        assert_eq!(find("world"), Pos::new(6, 11));
        assert_eq!(find("hello"), Pos::new(0, 5));
        assert_eq!(find("o w"), Pos::new(4, 7));
        assert_eq!(find("ll"), Pos::new(2, 4));
        assert_eq!(find("hello world"), Pos::new(0, 11));
        assert_eq!(find("hello world "), Pos::new(-1, -1));
        assert_eq!(find("world"), Pos::new(6, 11));

        let p = hay.index_str(&String::from("world"));
        assert_eq!(p, Pos::new(6, 11));
        assert_eq!(p.get(0), 6);
        assert_eq!(p.get(1), 11);
        assert_eq!(hay.index("world"), Pos::new(6, 11));
        assert_eq!(hay.index_str(&String::new()), Pos::new(-1, -1));
    }

    #[test]
    fn find_byte_boundaries() {
        for b in [0u8, 1, 65, 127, 128, 255] {
            let other = b.wrapping_add(1);
            assert_eq!(find_byte(&[], b), None);
            for len in 0..40usize {
                let hay = vec![other; len];
                assert_eq!(find_byte(&hay, b), None, "b={b} len={len}");
            }
            for len in 1..40usize {
                for pos in 0..len {
                    let mut hay = vec![other; len];
                    hay[pos] = b;
                    assert_eq!(find_byte(&hay, b), Some(pos), "b={b} len={len} pos={pos}");
                }
            }
            // First match across SWAR chunk boundaries.
            let mut hay = vec![b; 40];
            hay[..8].fill(other);
            hay[8] = b;
            assert_eq!(find_byte(&hay, b), Some(8), "b={b}");
            hay[..9].fill(other);
            hay[9] = b;
            assert_eq!(find_byte(&hay, b), Some(9), "b={b}");
            hay[..16].fill(other);
            hay[16] = b;
            assert_eq!(find_byte(&hay, b), Some(16), "b={b}");
        }
    }

    #[test]
    fn index_long_and_boundaries() {
        for &pos in &[
            0usize, 1, 6, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 100, 126, 127, 128, 129, 255,
            256,
        ] {
            let mut hv = vec![b'.'; pos + 20];
            hv[pos] = b'Z';
            let hay = String::from_bytes(&hv);
            assert_eq!(
                hay.index_bytes(b"Z"),
                Pos::new(pos as i64, pos as i64 + 1),
                "single at {pos}"
            );

            let mut hv2 = vec![b'.'; pos + 20];
            hv2[pos..pos + 5].copy_from_slice(b"abcde");
            hv2[pos + 10] = b'Z';
            let hay2 = String::from_bytes(&hv2);
            assert_eq!(
                hay2.index_bytes(b"abcde"),
                Pos::new(pos as i64, pos as i64 + 5),
                "pattern at {pos}"
            );
            assert_eq!(
                hay2.index_bytes(b"cde"),
                Pos::new((pos + 2) as i64, (pos + 5) as i64),
                "subpattern at {pos}"
            );
        }
    }

    #[test]
    fn index_repeats_and_overlap() {
        type IndexCase<'a> = (&'a [u8], &'a [u8], (i64, i64));
        let cases: &[IndexCase] = &[
            (b"aaaaaa", b"aa", (0, 2)),
            (b"baaaaaa", b"aaa", (1, 4)),
            (b"abcabcabd", b"abcabd", (3, 9)),
            (b"ababababababx", b"abababx", (6, 13)),
            (b"aaab", b"aab", (1, 4)),
            (b"aabaabaaab", b"aaab", (6, 10)),
            (b"xyz", b"xy", (0, 2)),
            (b"xyz", b"yz", (1, 3)),
            (b"xyz", b"xz", (-1, -1)),
            (
                b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab",
                b"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaac",
                (-1, -1),
            ),
            (b"\x00\xff\x80\x7f", b"\xff\x80", (1, 3)),
            (b"\x00\x00\x00", b"\x00\x00", (0, 2)),
            (b"\xff\xff\xff", b"\xff", (0, 1)),
            (b"ab", b"ab", (0, 2)),
            (b"ab", b"abc", (-1, -1)),
            (b"abc", b"", (-1, -1)),
            (b"", b"", (-1, -1)),
        ];
        for &(h, n, (f, e)) in cases {
            assert_eq!(
                String::from_bytes(h).index_bytes(n),
                Pos::new(f, e),
                "hay={h:?} needle={n:?}"
            );
        }
    }

    #[test]
    fn index_matches_naive_exhaustive() {
        fn all_strings(alphabet: &[u8], max_len: usize) -> Vec<Vec<u8>> {
            let mut all = vec![Vec::new()];
            let mut cur = vec![Vec::new()];
            for _ in 0..max_len {
                let mut next = Vec::new();
                for p in &cur {
                    for &c in alphabet {
                        let mut v = p.clone();
                        v.push(c);
                        next.push(v);
                    }
                }
                all.extend(next.iter().cloned());
                cur = next;
            }
            all
        }

        let haystacks = all_strings(b"ab", 6);
        let needles = all_strings(b"ab", 4);
        for h in &haystacks {
            let hs = String::from_bytes(h);
            for n in &needles {
                assert_eq!(
                    hs.index_bytes(n),
                    naive_index(h, n),
                    "hay={h:?} needle={n:?}"
                );
            }
        }
    }

    #[test]
    fn index_matches_naive_random() {
        let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
        let alphabet = [0u8, 1, 97, 98, 99, 127, 128, 255];
        for _ in 0..3000 {
            let hlen = rng.below(80);
            let nlen = rng.below(10);
            let hay: Vec<u8> = (0..hlen)
                .map(|_| alphabet[rng.below(alphabet.len())])
                .collect();
            let needle: Vec<u8> = (0..nlen)
                .map(|_| alphabet[rng.below(alphabet.len())])
                .collect();
            let hs = String::from_bytes(&hay);
            let got = hs.index_bytes(&needle);
            assert_eq!(
                got,
                naive_index(&hay, &needle),
                "hay={hay:?} needle={needle:?}"
            );
            if !needle.is_empty() && needle.len() <= hay.len() {
                let ns = String::from_bytes(&needle);
                assert_eq!(hs.index_str(&ns), got);
            }
        }
    }

    #[test]
    fn randomized_operations_match_model() {
        let mut rng = Rng(0x1234_5678_9ABC_DEF0);
        let alphabet = [0u8, 1, 65, 97, 98, 127, 128, 255];
        let mut s = String::new();
        let mut model: Vec<u8> = Vec::new();

        for step in 0..1500 {
            let op = rng.below(10);
            match op {
                0 => {
                    let n = rng.below(25);
                    let bytes: Vec<u8> = (0..n)
                        .map(|_| alphabet[rng.below(alphabet.len())])
                        .collect();
                    s.push_bytes(&bytes);
                    model.extend_from_slice(&bytes);
                }
                1 => {
                    let b = alphabet[rng.below(alphabet.len())];
                    s.push_byte(b);
                    model.push(b);
                }
                2 => {
                    let n = rng.below(350);
                    let bytes: Vec<u8> = (0..n)
                        .map(|_| alphabet[rng.below(alphabet.len())])
                        .collect();
                    s.assign(&bytes);
                    model.clear();
                    model.extend_from_slice(&bytes);
                }
                3 => {
                    let n = rng.below(450);
                    s.resize(n);
                    model.resize(n, 0);
                }
                4 => {
                    s.clear();
                    model.clear();
                }
                5 => {
                    let n = rng.below(600);
                    s.reserve(n);
                }
                6 => {
                    let n = rng.below(600);
                    s.allocate(n);
                }
                7 => {
                    s.shrink_to_fit();
                }
                8 => {
                    let n = model.len();
                    s.push_self();
                    model.extend_from_within(..n);
                }
                _ => {
                    if !model.is_empty() {
                        let i = rng.below(model.len());
                        let v = rng.below(256) as u8;
                        s.as_bytes_mut()[i] = v;
                        model[i] = v;
                    }
                }
            }
            assert_eq!(s.as_bytes(), model.as_slice(), "step {step} op {op}");
            assert_eq!(s.len(), model.len(), "step {step} op {op}");
            assert_invariants(&s);
        }
    }

    #[test]
    fn clone_is_independent() {
        let mut a = String::from("hello");
        a.reserve(SSO_BUFFER + 100);
        let mut b = a.clone();
        assert_eq!(a, b);
        assert!(!b.is_heap()); // clone uses assign semantics, not source capacity
        b.push_str(" world");
        b.as_bytes_mut()[0] = b'H';
        assert_eq!(a, "hello");
        assert_eq!(b, "Hello world");
        assert_invariants(&a);
        assert_invariants(&b);

        let mut big = String::with_fill(300, b'x');
        big.push_str("tail");
        let mut c = big.clone();
        assert!(c.is_heap());
        assert_eq!(c, big);
        c.as_bytes_mut()[0] = b'y';
        assert_eq!(big[0], b'x');
        assert_eq!(c[0], b'y');
        assert_invariants(&big);
        assert_invariants(&c);
    }

    #[test]
    fn collect_and_vt_are_callable() {
        String::collect();
        let _ = check_vt100();
        assert!(std::mem::size_of::<String>() >= SSO_CAP);
    }
}
