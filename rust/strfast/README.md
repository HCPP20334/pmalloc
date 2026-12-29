# strfast (Rust port)

Pure-Rust port of `src/strfast.hpp`: SSO byte string, ANSI color helpers and substring search.

```rust
use strfast::{Pos, String};

let mut s = String::new();
s += "hello";
s += b' ';
s.push_str("world");
assert_eq!(s, "hello world");

let p = s.index_str(&String::from("world"));
assert_eq!(p, Pos::new(6, 11));
assert_eq!(s.mark(p), "hello [world]");
```

## Mapping

| C++ | Rust |
|---|---|
| `str::string` / `str::string_fast` | `strfast::String` / `strfast::StringFast` |
| `str::pos` | `strfast::Pos` (`_f`, `_e`, `get(i)`, `new(f, e)`) |
| `str::ct` | `strfast::Color` (alias `strfast::Ct`) |
| `str::is_colored_buffer` | `is_colored_buffer()` / `set_colored_buffer(bool)` (atomic) |
| `str::checkVT100()` | `check_vt100()` |
| `string::colors_on()` | `colors_on()` |
| `string::push_color_rgba(ct)` | `String::push_color_rgba(Color)` |
| `string::colorEnd()` | `String::color_end()` |
| `string::indexStr(needle)` | `String::index_str(&needle)` / `index_bytes(&[u8])` |
| `string::mark(pos)` | `String::mark(Pos)` |
| `string::c_str()` | `String::c_str()` / `as_bytes_with_nul()` (slice incl. trailing NUL; embedded NULs allowed) |
| `string::collect()` | `String::collect()` (no-op) |
| `STR_SSO_CAP` / `SSO_LOW` | `SSO_CAP` / `SSO_BUFFER`, feature `sso-low` (32 instead of 128) |

## Differences from the C++ header

- Storage uses the Rust global allocator (`Vec<u8>`) instead of `pmalloc`; `collect()` is a no-op.
- `indexStr` is implemented as a safe 8-byte SWAR scan instead of AVX2/SSE2 intrinsics; results are identical.
- `operator[]` is bounds-checked (`Index`/`IndexMut` panic on OOB); C++ `operator[]` is unchecked.
- Lengths `>= usize::MAX / 2` panic; OOM uses Rust's allocation error handler (abort by default) instead of `std::bad_alloc`.
- `capacity()` is `Vec::capacity() - 1` (always `>= len()`); `reserve`/`allocate`/`shrink_to_fit` keep the C++ heap/inline transition rules.
- `s += s` is rejected by the borrow checker; use `s.push_self()` for the alias-safe self-append case.
- The only `unsafe` block is the Windows `check_vt100` FFI shim; everything else is safe Rust.

## Tests

```sh
cargo test
cargo test --features sso-low
```

## Benchmarks

`benches/bench_str.rs` ports the `MEMORY & STRINGS` section of `bench_str.cpp`
(`std::string` vs `str::string`): same 10 workloads, iteration counts and
warm-up + median of 7 rounds. `benches/bench_str.cpp` is the C++ half built
against repo `src/strfast.hpp` (pmalloc + AVX2). `cargo bench` compiles and runs
it automatically and prints a combined table with `std::string`, `str::string`,
`Vec<u8>`, `strfast::String`, `Rust/C++` (`strfast` ns / `str::string` ns) and
GB/s for the `append_64KB` rows. The `sso-low` feature also defines `SSO_LOW`
for the C++ half.

```sh
cargo bench
cargo bench --features sso-low
```

- Compiler probe on Windows: `clang-cl`, `cl`, `clang++`, `g++`; elsewhere
  `clang++`, `g++`, `c++`. Override with `STRFAST_CPP_CXX=<compiler>`, skip the
  C++ half with `STRFAST_BENCH_NO_CPP=1`. Build output goes to `target/bench-cpp/`.
  If no compiler works, only the Rust table is printed. `benches/bench_str.cpp`
  also runs standalone (`bench_str_cpp.exe` / `--csv`; see its header).
- The std baseline is `Vec<u8>`: Rust's `std::string::String` is UTF-8-only and has no
  byte-level `assign`/`append` matching `std::string`. `str::string` uses C++ `pmalloc`,
  `std::string` uses the C++ runtime allocator, and `Vec<u8>` uses the Rust global
  (system) allocator; SSO rows compare against a non-SSO `Vec<u8>`.
