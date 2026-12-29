//! Rust half of the `MEMORY & STRINGS` section of `bench_str.cpp`
//! (`std::string` vs `str::string`), plus automatic run of the C++ half
//! (`benches/bench_str.cpp`) for a side-by-side table.
//!
//! Run with:
//!
//! ```sh
//! cargo bench --bench bench_str
//! cargo bench --bench bench_str --features sso-low
//! ```
//!
//! Rust's standard growable byte buffer is `Vec<u8>` (`std::string::String` is
//! UTF-8 only and has no byte-level `assign`/`append`), so `Vec<u8>` is used as
//! the `std` baseline.
//!
//! `cargo bench` compiles and runs `benches/bench_str.cpp` against repo
//! `src/strfast.hpp` (pmalloc + AVX2 when the compiler supports it) and prints
//! a combined C++/Rust table. If no working C++ compiler is found, only the
//! Rust table is printed. Environment overrides:
//!
//! - `STRFAST_CPP_CXX` — C++ compiler to use (default: probe `clang-cl`, `cl`,
//!   `clang++`, `g++` on Windows; `clang++`, `g++`, `c++` elsewhere).
//! - `STRFAST_BENCH_NO_CPP=1` — skip the C++ half.
//!
//! The harness mirrors `measure_ns`, `print_header` and `print_row` from
//! `bench_str.cpp`: one warm-up call, 7 timed rounds, median ns/op. Operations
//! return a checksum that depends on the produced bytes, passed through
//! `std::hint::black_box`, so the optimizer cannot elide the work.

use std::env;
use std::fs;
use std::hint::black_box;
use std::path::Path;
use std::process::Command;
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

struct Row {
    name: &'static str,
    std_ns: f64,
    str_ns: f64,
    bytes: f64,
}

impl Row {
    fn new(name: &'static str, std_ns: f64, str_ns: f64, bytes: f64) -> Self {
        Self {
            name,
            std_ns,
            str_ns,
            bytes,
        }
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

fn bench_memory_and_strings() -> Vec<Row> {
    let mut rows = Vec::new();

    let data4k = make_payload(4096, 0x1234_5678);
    let chunk64 = make_payload(64, 0xCAFE_BABE);

    {
        let t_std = measure_ns(200_000, || run_ctor_bench::<Vec<u8>>(&data4k, 32));
        let t_str = measure_ns(200_000, || run_ctor_bench::<StrfastString>(&data4k, 32));
        rows.push(Row::new("ctor_32B (str SSO)", t_std, t_str, 0.0));
    }
    {
        let t_std = measure_ns(200_000, || run_ctor_bench::<Vec<u8>>(&data4k, 100));
        let t_str = measure_ns(200_000, || run_ctor_bench::<StrfastString>(&data4k, 100));
        rows.push(Row::new("ctor_100B (str SSO)", t_std, t_str, 0.0));
    }
    {
        let t_std = measure_ns(100_000, || run_ctor_bench::<Vec<u8>>(&data4k, 512));
        let t_str = measure_ns(100_000, || run_ctor_bench::<StrfastString>(&data4k, 512));
        rows.push(Row::new("ctor_512B (heap)", t_std, t_str, 0.0));
    }
    {
        let t_std = measure_ns(50_000, || run_ctor_bench::<Vec<u8>>(&data4k, 4096));
        let t_str = measure_ns(50_000, || run_ctor_bench::<StrfastString>(&data4k, 4096));
        rows.push(Row::new("ctor_4KB (heap)", t_std, t_str, 0.0));
    }
    {
        let src_std = Vec::from(&data4k[..1024]);
        let src_str = StrfastString::from_bytes(&data4k[..1024]);
        let t_std = measure_ns(100_000, || run_copy_bench(&src_std));
        let t_str = measure_ns(100_000, || run_copy_bench(&src_str));
        rows.push(Row::new("copy_1KB (heap)", t_std, t_str, 0.0));
    }
    {
        let mut dst_std: Vec<u8> = Vec::new();
        let mut dst_str = StrfastString::new();
        dst_std.reserve_bytes(512);
        dst_str.reserve_bytes(512);
        let t_std = measure_ns(200_000, || run_assign_reused(&mut dst_std, &data4k, 512));
        let t_str = measure_ns(200_000, || run_assign_reused(&mut dst_str, &data4k, 512));
        rows.push(Row::new("assign_512B (reused)", t_std, t_str, 0.0));
    }
    {
        let t_std = measure_ns(10_000, || run_append_chars::<Vec<u8>>(4096));
        let t_str = measure_ns(10_000, || run_append_chars::<StrfastString>(4096));
        rows.push(Row::new("append_char_x4096", t_std, t_str, 0.0));
    }
    {
        let t_std = measure_ns(5_000, || {
            run_append_chunks::<Vec<u8>>(&chunk64, 1024, false)
        });
        let t_str = measure_ns(5_000, || {
            run_append_chunks::<StrfastString>(&chunk64, 1024, false)
        });
        rows.push(Row::new("append_64KB (grow)", t_std, t_str, 65536.0));
    }
    {
        let t_std = measure_ns(10_000, || {
            run_append_chunks::<Vec<u8>>(&chunk64, 1024, true)
        });
        let t_str = measure_ns(10_000, || {
            run_append_chunks::<StrfastString>(&chunk64, 1024, true)
        });
        rows.push(Row::new("append_64KB (reserved)", t_std, t_str, 65536.0));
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
        rows.push(Row::new("alloc_churn_1024_mixed", t_std, t_str, 0.0));
    }

    rows
}

struct CppRow {
    name: String,
    std_ns: f64,
    str_ns: f64,
    bytes: f64,
}

fn is_msvc_style(compiler: &str) -> bool {
    let stem = Path::new(compiler)
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or(compiler)
        .to_ascii_lowercase();
    stem == "cl" || stem == "clang-cl"
}

fn compiler_candidates() -> Vec<String> {
    if let Ok(cxx) = env::var("STRFAST_CPP_CXX") {
        let cxx = cxx.trim();
        if !cxx.is_empty() {
            return vec![cxx.to_owned()];
        }
    }
    let list: &[&str] = if cfg!(windows) {
        &["clang-cl", "cl", "clang++", "g++"]
    } else {
        &["clang++", "g++", "c++"]
    };
    list.iter().map(|s| (*s).to_owned()).collect()
}

fn compile_cpp(cxx: &str, build_dir: &Path, exe_name: &str) -> Result<(), String> {
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR"));
    let source = manifest.join("benches").join("bench_str.cpp");
    let include = manifest.join("..").join("..").join("src");
    let is_x86 = cfg!(any(target_arch = "x86_64", target_arch = "x86"));

    let mut cmd = Command::new(cxx);
    cmd.current_dir(build_dir);
    if is_msvc_style(cxx) {
        cmd.arg("/nologo")
            .arg("/EHsc")
            .arg("/O2")
            .arg("/std:c++20")
            .arg("/DNDEBUG")
            .arg("/I")
            .arg(&include);
        if is_x86 {
            cmd.arg("/arch:AVX2");
        }
        if cfg!(feature = "sso-low") {
            cmd.arg("/DSSO_LOW");
        }
        cmd.arg(&source)
            .arg(format!("/Fe{exe_name}"))
            .arg("/Fobench_str.obj");
        if cfg!(windows) {
            cmd.arg("/link").arg("advapi32.lib");
        }
    } else {
        cmd.arg("-O2")
            .arg("-std=c++20")
            .arg("-DNDEBUG")
            .arg("-I")
            .arg(&include);
        if is_x86 {
            cmd.arg("-mavx2");
        }
        if cfg!(feature = "sso-low") {
            cmd.arg("-DSSO_LOW");
        }
        cmd.arg(&source).arg("-o").arg(exe_name);
    }

    let out = cmd.output().map_err(|e| format!("spawn {cxx}: {e}"))?;
    if out.status.success() {
        return Ok(());
    }
    let stderr = String::from_utf8_lossy(&out.stderr);
    let stdout = String::from_utf8_lossy(&out.stdout);
    let combined = format!("{stdout}{stderr}");
    let first: Vec<&str> = combined
        .lines()
        .filter(|l| !l.trim().is_empty())
        .take(4)
        .collect();
    Err(format!("{cxx}: {}", first.join(" | ")))
}

fn parse_cpp_csv(stdout: &str) -> Option<Vec<CppRow>> {
    let mut rows = Vec::new();
    for line in stdout.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with("name,") {
            continue;
        }
        let mut parts = line.split(',');
        let name = parts.next()?.to_owned();
        let std_ns = parts.next()?.parse::<f64>().ok()?;
        let str_ns = parts.next()?.parse::<f64>().ok()?;
        let bytes = parts.next()?.parse::<f64>().ok()?;
        rows.push(CppRow {
            name,
            std_ns,
            str_ns,
            bytes,
        });
    }
    if rows.is_empty() {
        None
    } else {
        Some(rows)
    }
}

fn run_cpp_bench() -> Option<(String, Vec<CppRow>)> {
    if env::var("STRFAST_BENCH_NO_CPP").is_ok_and(|v| !v.is_empty() && v != "0") {
        return None;
    }

    let build_dir = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("target")
        .join("bench-cpp");
    if let Err(e) = fs::create_dir_all(&build_dir) {
        eprintln!(
            "note: C++ reference skipped: cannot create {}: {e}",
            build_dir.display()
        );
        return None;
    }

    let exe_name = if cfg!(windows) {
        "bench_str_cpp.exe"
    } else {
        "bench_str_cpp"
    };
    let exe = build_dir.join(exe_name);

    let mut errors = Vec::new();
    let mut compiler = None;
    for cxx in compiler_candidates() {
        match compile_cpp(&cxx, &build_dir, exe_name) {
            Ok(()) => {
                compiler = Some(cxx);
                break;
            }
            Err(e) => errors.push(e),
        }
    }
    let Some(compiler) = compiler else {
        eprintln!(
            "note: C++ reference skipped (no working C++ compiler; set STRFAST_CPP_CXX or STRFAST_BENCH_NO_CPP=1)"
        );
        for e in errors.iter().take(4) {
            eprintln!("  {e}");
        }
        return None;
    };

    let out = match Command::new(&exe).arg("--csv").output() {
        Ok(out) if out.status.success() => out,
        Ok(out) => {
            eprintln!(
                "note: C++ reference failed ({}): {}",
                out.status,
                String::from_utf8_lossy(&out.stderr).trim()
            );
            return None;
        }
        Err(e) => {
            eprintln!("note: C++ reference failed to run: {e}");
            return None;
        }
    };
    let stdout = String::from_utf8_lossy(&out.stdout);
    let Some(rows) = parse_cpp_csv(&stdout) else {
        eprintln!("note: C++ reference produced unparseable CSV");
        return None;
    };

    Some((compiler, rows))
}

fn print_rust_table(rows: &[Row]) {
    print_header("MEMORY & STRINGS", "std::Vec<u8>", "strfast::String");
    for row in rows {
        print_row(row.name, row.std_ns, row.str_ns, row.bytes);
    }
}

fn print_combined(compiler: &str, cpp_rows: &[CppRow], rust_rows: &[Row]) {
    let flags = if cfg!(any(target_arch = "x86_64", target_arch = "x86")) {
        "-O2, AVX2"
    } else {
        "-O2"
    };
    println!("\nC++ reference: {compiler} ({flags}, pmalloc) | Rust: release, global allocator");
    println!("\n=== MEMORY & STRINGS ===");
    println!(
        "{:<28} {:>12} {:>12} {:>12} {:>16} {:>9}  {:<15}",
        "benchmark",
        "std::string",
        "str::string",
        "std::Vec<u8>",
        "strfast::String",
        "Rust/C++",
        "GB/s C++ / Rust"
    );
    println!(
        "{:<28} {:>12} {:>12} {:>12} {:>16} {:>9}  {:<15}",
        "-".repeat(28),
        "-".repeat(12),
        "-".repeat(12),
        "-".repeat(12),
        "-".repeat(16),
        "-".repeat(9),
        "-".repeat(15)
    );
    for rust in rust_rows {
        let Some(cpp) = cpp_rows.iter().find(|r| r.name == rust.name) else {
            continue;
        };
        let ratio = rust.str_ns / cpp.str_ns;
        let gbps = if rust.bytes > 0.0 {
            format!(
                "{:.2} / {:.2}",
                cpp.bytes / cpp.str_ns,
                rust.bytes / rust.str_ns
            )
        } else {
            String::new()
        };
        println!(
            "{:<28} {:>9.1} ns {:>9.1} ns {:>9.1} ns {:>13.1} ns {:>8.2}x  {:<15}",
            rust.name, cpp.std_ns, cpp.str_ns, rust.std_ns, rust.str_ns, ratio, gbps
        );
    }
    println!(
        "\nRust/C++ = strfast::String ns / str::string ns (>1 means C++ str::string is faster)"
    );
    println!(
        "std::string uses the C++ runtime allocator; str::string uses pmalloc; Vec<u8> uses the Rust global allocator."
    );
}

fn main() {
    println!("SSO_CAP: {SSO_CAP} | std baseline: Vec<u8> | rounds: {DEFAULT_ROUNDS}");
    let rust_rows = bench_memory_and_strings();
    if let Some((compiler, cpp_rows)) = run_cpp_bench() {
        print_combined(&compiler, &cpp_rows, &rust_rows);
    } else {
        print_rust_table(&rust_rows);
    }
}
