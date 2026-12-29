//! Rust port of the `MEMORY & STRINGS` section of `bench_str.cpp`
//! (`std::string` vs `str::string`).
//!
//! Run with:
//!
//! ```sh
//! cargo bench
//! cargo bench --features sso-low
//! ```
//!
//! The C++ benchmark compares `std::string` with `str::string`. Rust's standard
//! growable byte buffer is `Vec<u8>` (`std::string::String` is UTF-8 only and has no
//! byte-level `assign`/`append`), so `Vec<u8>` is used as the `std` baseline.
//!
//! The harness mirrors `measure_ns`, `print_header` and `print_row` from
//! `bench_str.cpp`: one warm-up call, 7 timed rounds, median ns/op. Operations
//! return a checksum that depends on the produced bytes, passed through
//! `std::hint::black_box`, so the optimizer cannot elide the work.

use std::hint::black_box;
use std::time::Instant;
use strfast::{String as StrfastString, SSO_CAP};

const COL_WIDTH: usize = 15;
const DEFAULT_ROUNDS: usize = 7;

fn measure_ns<F: FnMut() -> u64>(iters: usize, mut f: F) -> f64 {
    measure_ns_rounds(iters, &mut f, DEFAULT_ROUNDS)
}

fn measure_ns_rounds<F: FnMut() -> u64>(iters: usize, f: &mut F, rounds: usize) -> f64 {
    let warm = f();
    black_box(warm);

    let mut samples = Vec::with_capacity(rounds);
    for _ in 0..rounds {
        let t0 = Instant::now();
        let mut acc = 0u64;
        for _ in 0..iters {
            acc ^= f();
        }
        let elapsed = t0.elapsed();
        black_box(acc);
        samples.push(elapsed.as_nanos() as f64 / iters as f64);
    }
    samples.sort_by(|a, b| a.partial_cmp(b).unwrap());
    samples[rounds / 2]
}

fn print_header(section: &str, col1: &str, col2: &str) {
    println!("\n=== {section} ===");
    println!(
        "{:<28} {:>COL_WIDTH$} {:>COL_WIDTH$} {:>10}",
        "benchmark", col1, col2, "speedup"
    );
    println!(
        "{:<28} {:>COL_WIDTH$} {:>COL_WIDTH$} {:>10}",
        "-".repeat(28),
        "-".repeat(COL_WIDTH),
        "-".repeat(COL_WIDTH),
        "-".repeat(10)
    );
}

fn print_row(name: &str, base_ns: f64, fast_ns: f64, bytes_per_op: f64) {
    let ratio = base_ns / fast_ns;
    if bytes_per_op > 0.0 {
        let base_gb = bytes_per_op / base_ns;
        let fast_gb = bytes_per_op / fast_ns;
        println!(
            "{:<28} {:>12.1} ns {:>12.1} ns {:>8.2}x  ({:.2} vs {:.2} GB/s)",
            name, base_ns, fast_ns, ratio, base_gb, fast_gb
        );
    } else {
        println!(
            "{:<28} {:>12.1} ns {:>12.1} ns {:>8.2}x",
            name, base_ns, fast_ns, ratio
        );
    }
}

fn make_payload(n: usize, seed: u32) -> Vec<u8> {
    let mut s = vec![b' '; n];
    let mut x = seed;
    for b in &mut s {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        *b = b'a' + (x % 24) as u8;
    }
    s
}

/// The subset of string operations exercised by the C++ benchmark section.
trait BenchString: Sized {
    fn new_empty() -> Self;
    fn from_bytes(bytes: &[u8]) -> Self;
    fn clone_bench(&self) -> Self;
    fn assign_bytes(&mut self, bytes: &[u8]);
    fn reserve_bytes(&mut self, n: usize);
    fn push_one(&mut self, b: u8);
    fn append_bytes(&mut self, bytes: &[u8]);
    fn byte_len(&self) -> usize;
    fn byte_at(&self, i: usize) -> u8;
    fn data_ptr(&self) -> *const u8;
}

/// `std::string` counterpart in the Rust standard library: a growable byte buffer.
/// (`Vec::clear` + `extend_from_slice` mirrors `assign` while reusing capacity.)
impl BenchString for Vec<u8> {
    fn new_empty() -> Self {
        Vec::new()
    }

    fn from_bytes(bytes: &[u8]) -> Self {
        bytes.to_vec()
    }

    fn clone_bench(&self) -> Self {
        self.clone()
    }

    fn assign_bytes(&mut self, bytes: &[u8]) {
        self.clear();
        self.extend_from_slice(bytes);
    }

    fn reserve_bytes(&mut self, n: usize) {
        self.reserve(n);
    }

    fn push_one(&mut self, b: u8) {
        self.push(b);
    }

    fn append_bytes(&mut self, bytes: &[u8]) {
        self.extend_from_slice(bytes);
    }

    fn byte_len(&self) -> usize {
        self.len()
    }

    fn byte_at(&self, i: usize) -> u8 {
        self[i]
    }

    fn data_ptr(&self) -> *const u8 {
        self.as_ptr()
    }
}

/// `str::string` counterpart: the pure-Rust port under test.
impl BenchString for StrfastString {
    fn new_empty() -> Self {
        StrfastString::new()
    }

    fn from_bytes(bytes: &[u8]) -> Self {
        StrfastString::from_bytes(bytes)
    }

    fn clone_bench(&self) -> Self {
        self.clone()
    }

    fn assign_bytes(&mut self, bytes: &[u8]) {
        StrfastString::assign(self, bytes);
    }

    fn reserve_bytes(&mut self, n: usize) {
        StrfastString::reserve(self, n);
    }

    fn push_one(&mut self, b: u8) {
        self.push_byte(b);
    }

    fn append_bytes(&mut self, bytes: &[u8]) {
        self.push_bytes(bytes);
    }

    fn byte_len(&self) -> usize {
        StrfastString::len(self)
    }

    fn byte_at(&self, i: usize) -> u8 {
        self[i]
    }

    fn data_ptr(&self) -> *const u8 {
        self.as_ptr()
    }
}

fn run_ctor_bench<S: BenchString>(src: &[u8], len: usize) -> u64 {
    let s = S::from_bytes(&src[..len]);
    black_box(s.data_ptr());
    (s.byte_len() as u64) ^ (s.byte_at(len - 1) as u64)
}

fn run_copy_bench<S: BenchString>(src: &S) -> u64 {
    let copy = src.clone_bench();
    black_box(copy.data_ptr());
    (copy.byte_len() as u64) ^ (copy.byte_at(copy.byte_len() - 1) as u64)
}

fn run_assign_reused<S: BenchString>(dst: &mut S, src: &[u8], len: usize) -> u64 {
    dst.assign_bytes(&src[..len]);
    black_box(dst.data_ptr());
    (dst.byte_len() as u64) ^ (dst.byte_at(len - 1) as u64)
}

fn run_append_chars<S: BenchString>(count: usize) -> u64 {
    let mut s = S::new_empty();
    for i in 0..count {
        s.push_one(b'a' + (i & 15) as u8);
    }
    black_box(s.data_ptr());
    (s.byte_len() as u64) ^ (s.byte_at(count - 1) as u64)
}

fn run_append_chunks<S: BenchString>(chunk: &[u8], chunks: usize, pre_reserve: bool) -> u64 {
    let mut s = S::new_empty();
    if pre_reserve {
        s.reserve_bytes(chunk.len() * chunks);
    }
    for _ in 0..chunks {
        s.append_bytes(chunk);
    }
    black_box(s.data_ptr());
    (s.byte_len() as u64) ^ (s.byte_at(s.byte_len() - 1) as u64)
}

fn run_churn_batch<S: BenchString>(pool: &[u8], sizes: &[usize]) -> u64 {
    let mut v: Vec<S> = Vec::with_capacity(sizes.len());
    for &sz in sizes {
        v.push(S::from_bytes(&pool[..sz]));
    }
    black_box(v.as_ptr());
    let last = v.last().map_or(0, |s| s.byte_len());
    (v.len() as u64) ^ (last as u64)
}

fn bench_memory_and_strings() {
    print_header("MEMORY & STRINGS", "std::Vec<u8>", "strfast::String");

    let data4k = make_payload(4096, 0x1234_5678);
    let chunk64 = make_payload(64, 0xCAFE_BABE);

    {
        let t_std = measure_ns(200_000, || run_ctor_bench::<Vec<u8>>(&data4k, 32));
        let t_str = measure_ns(200_000, || run_ctor_bench::<StrfastString>(&data4k, 32));
        print_row("ctor_32B (str SSO)", t_std, t_str, 0.0);
    }
    {
        let t_std = measure_ns(200_000, || run_ctor_bench::<Vec<u8>>(&data4k, 100));
        let t_str = measure_ns(200_000, || run_ctor_bench::<StrfastString>(&data4k, 100));
        print_row("ctor_100B (str SSO)", t_std, t_str, 0.0);
    }
    {
        let t_std = measure_ns(100_000, || run_ctor_bench::<Vec<u8>>(&data4k, 512));
        let t_str = measure_ns(100_000, || run_ctor_bench::<StrfastString>(&data4k, 512));
        print_row("ctor_512B (heap)", t_std, t_str, 0.0);
    }
    {
        let t_std = measure_ns(50_000, || run_ctor_bench::<Vec<u8>>(&data4k, 4096));
        let t_str = measure_ns(50_000, || run_ctor_bench::<StrfastString>(&data4k, 4096));
        print_row("ctor_4KB (heap)", t_std, t_str, 0.0);
    }
    {
        let src_std = Vec::from(&data4k[..1024]);
        let src_str = StrfastString::from_bytes(&data4k[..1024]);
        let t_std = measure_ns(100_000, || run_copy_bench(&src_std));
        let t_str = measure_ns(100_000, || run_copy_bench(&src_str));
        print_row("copy_1KB (heap)", t_std, t_str, 0.0);
    }
    {
        let mut dst_std: Vec<u8> = Vec::new();
        let mut dst_str = StrfastString::new();
        dst_std.reserve_bytes(512);
        dst_str.reserve_bytes(512);
        let t_std = measure_ns(200_000, || run_assign_reused(&mut dst_std, &data4k, 512));
        let t_str = measure_ns(200_000, || run_assign_reused(&mut dst_str, &data4k, 512));
        print_row("assign_512B (reused)", t_std, t_str, 0.0);
    }
    {
        let t_std = measure_ns(10_000, || run_append_chars::<Vec<u8>>(4096));
        let t_str = measure_ns(10_000, || run_append_chars::<StrfastString>(4096));
        print_row("append_char_x4096", t_std, t_str, 0.0);
    }
    {
        let t_std = measure_ns(5_000, || {
            run_append_chunks::<Vec<u8>>(&chunk64, 1024, false)
        });
        let t_str = measure_ns(5_000, || {
            run_append_chunks::<StrfastString>(&chunk64, 1024, false)
        });
        print_row("append_64KB (grow)", t_std, t_str, 65536.0);
    }
    {
        let t_std = measure_ns(10_000, || {
            run_append_chunks::<Vec<u8>>(&chunk64, 1024, true)
        });
        let t_str = measure_ns(10_000, || {
            run_append_chunks::<StrfastString>(&chunk64, 1024, true)
        });
        print_row("append_64KB (reserved)", t_std, t_str, 65536.0);
    }
    {
        let mut sizes = vec![0usize; 1024];
        let mut x = 0x9E37_79B9u32;
        for sz in sizes.iter_mut() {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            *sz = 24 + (x % 2000) as usize;
        }
        let t_std = measure_ns(500, || run_churn_batch::<Vec<u8>>(&data4k, &sizes));
        let t_str = measure_ns(500, || run_churn_batch::<StrfastString>(&data4k, &sizes));
        print_row("alloc_churn_1024_mixed", t_std, t_str, 0.0);
    }
}

fn main() {
    println!("SSO_CAP: {SSO_CAP} | std baseline: Vec<u8> | rounds: {DEFAULT_ROUNDS}");
    bench_memory_and_strings();
}
