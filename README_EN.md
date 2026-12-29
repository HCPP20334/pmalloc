<div align="center">

# ⚡  (`pmalloc`)

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)
![Header-only](https://img.shields.io/badge/header--only-yes-2ea44f?style=for-the-badge)
![Windows](https://img.shields.io/badge/Windows-0078D6?style=for-the-badge&logo=windows&logoColor=white)
![Linux](https://img.shields.io/badge/Linux-333333?style=for-the-badge&logo=linux&logoColor=white)

</div>

A header-only C++20 slab allocator with thread-local heaps, a lock-free remote free queue and a cache for large blocks, plus a safe API on top of it. Built for PahomEngine and throughput-critical C++ and Rust programs.

| Module | What it gives you |
|---|---|
| `pmalloc` | `malloc`-style API, STL allocator, global `new`/`delete` |
| Safe API | checked `type<T>`, `vec`, `arr`, generation-checked `pptr` |
| `str::string` | small-string buffer and SIMD search |
| `pmalloc::job` | small thread pool with `parallel_for` |

Include `pmalloc_win.hpp` on Windows or `pmalloc_posix.hpp` on Linux. No library to link.

---

## 🛡️ Safe API: types and contract

| Mark | Meaning |
|---|---|
| ✅ | **Caught.** The program prints a diagnostic and calls `abort` (no exception). |
| ⚠️ | **Not caught.** The code compiles and runs with no check. |
| ⛔ | **Contract violation.** Undefined behavior, a data race or a deadlock. |

The safe API protects you while you work through its methods. A raw pointer or reference taken out of it follows ordinary C++ rules.

### `pmalloc::type<T>`: checked number

```cpp
using namespace pmalloc::literals;

pmalloc::type<int> a{5};     // explicit only
auto b = a + 10_i32;
int raw = b.get();           // a copy of the value

// Does not compile:
// pmalloc::type<int> c = 5;
// a + 1;
// a + 1_i64;
// pmalloc::type<int> d{5u};
```

`T` must be trivially copyable. The default value is zero.

| | Behavior |
|---|---|
| ✅ | Overflow in `+ - * / %`, compound assignments, `++ --`, unary minus |
| ✅ | Division or remainder by zero, `MIN / -1`, `MIN % -1` |
| ✅ | Unsigned wraparound (legal in plain C++, `abort` here) |
| ⚠️ | Writing to `.val` |
| ⚠️ | Operations through `safe()`: it is a `std::atomic_ref<T>` with **no overflow check** |
| ⛔ | Concurrent read and write without `safe()` or a mutex |

- `type<float>` and `type<double>` only store and compare. They have no arithmetic.
- There are no bit operations or shifts.
- "safe" in `safe()` means atomic, not checked.

**Literals:** `_i8 _u8 _i16 _u16 _i32 _u32 _i64 _u64`, `_f32`, `_d`.

- Decimal only: no `0x`, `0b` or `'`.
- `_f32` and `_d` need a decimal point: `1.0_f32`.
- A signed minimum cannot be written with a suffix: use `pmalloc::type<int>{INT_MIN}`.
- ✅ A number that does not fit in 64 bits is a compile-time error: `99999999999999999999_u64` does not compile.

### `pmalloc::arr<T, N>`: fixed-size array

```cpp
pmalloc::arr<int, 8> a;      // zero-initialized
a[0] = 1;
for (int &x : a) x += 1;
```

| | Behavior |
|---|---|
| ✅ | `a[i]` with `i >= N`, including a negative index |
| ⚠️ | `data()`, `begin()`, `end()`, the `arr` member, a stored `int&` |
| ⛔ | A reference or pointer used after the array is gone |

Aligned to 64 bytes, elements live inside the object. A large `N` on the stack will overflow it.

### `pmalloc::vec<T>`: dynamic array

```cpp
pmalloc::vec<pmalloc::type<int>> v;
v.push(10_i32);
v.emplace_back(20);

auto r = v.reference(0);     // checked reference
r.get() += 1_i32;

if (v.valid(r)) { /* get() will not abort */ }
```

Up to 32 elements are stored inline, more go to the heap. `T` must be movable. Out of memory means `abort`.

| Operation | `ref` afterwards |
|---|---|
| `reserve`, `push` or `emplace_back` that reallocates | ✅ `abort` on `get()` |
| `erase` (of at least one element), `clear`, `reset` | ✅ `abort` |
| copy or move assignment (both vectors) | ✅ `abort` |
| `push` without reallocation | still valid, as intended |
| `pop_back` | ✅ `abort`, even if the size grows again |
| `pop_back`, then `push` | ✅ `abort` (`pop_back` bumps the generation) |
| destruction of the vector | ⛔ the check reads a dead object; usually `abort`, not guaranteed |

| | Behavior |
|---|---|
| ✅ | `v[i]` with `i >= size()`, `front`/`back`/`pop_back` on an empty vector, `erase` out of range |
| ⚠️ | `T&` from `v[i]`, `front`, `back`, `emplace_back` after reallocation |
| ⚠️ | `data()` and iterators. `push` inside a range-for over the same vector leaves them dangling |
| ⛔ | Writing to `ptr`, `m_len`, `m_capacity`, `m_gen` (they are public) |
| ⛔ | Modifying the vector in one thread while another reads it |

`reference(i)` checks the index immediately: `i >= size()` is `abort`. The generation check happens in `get()`.

### `pptr`: object behind a handle

```cpp
auto h = pmalloc::pptr::ptr<Player>();
if (!h) return;                    // no free slot or out of memory

h->hp = 100;

pmalloc::pptr::del(h);             // returns bool
```

Handles can be copied. After `del` every copy is empty.

| Call | After `del` |
|---|---|
| `if (h)` | `false` |
| `h.get()` | `nullptr` |
| `h->` | ✅ `abort` (use-after-free) |
| second `del` | warning and `false`, **no `abort`** |

| | Behavior |
|---|---|
| ⚠️ | A stored `T*` from `get()` or `T&` to a field: dangling after `del` |
| ⚠️ | A forgotten `del`: leak, the destructor never runs |
| ⛔ | `h->` or `get()` while another thread may call `del`. Use `pin_guard` |
| ⛔ | One `handle` object read and written by different threads. Pass copies |
| ✅ | Over-aligned types (`alignof(T) > 16`) are aligned correctly up to 32768 bytes; larger alignments fail to allocate and return an empty handle |

- At most 4096 live objects. Each thread keeps up to 8 freed slots for itself, so a multithreaded program may hit the limit earlier.
- The destructor runs inside `del`, the memory is returned in batches of 512 per thread. `del(h, 0, 1)` returns it immediately.
- `del(h, 1)` also clears the handle you pass in.
- The double free warning can be turned off: `pmalloc::pptr::warn_double_free.store(false)`.

### `pin_guard`: access to a shared object

```cpp
if (pmalloc::pptr::pin_guard<Player> g{h}) {
    g->hp -= 10;
}
```

While `g` is alive, `del` from another thread waits. New pins fail once `del` has started.

| | Behavior |
|---|---|
| ⛔ | `del` of an object your thread has pinned: hangs |
| ⛔ | Thread A pins X and deletes Y while thread B pins Y and deletes X: deadlock |
| ⛔ | A pointer or reference that outlives `g` |
| ⛔ | Writing fields from several threads without atomics or a mutex: a pin is not a mutex |

Keep pins short: `del` spins while it waits.

### Outside the safe API

- `pm_malloc`, `pm_free`, `pm_realloc`, `pm_new`, `pm_delete`: raw pointers. Double and foreign frees are not caught. `pm_new<T>` honours `alignof(T)` and releases the block if the constructor throws.
- `str::string`: a fast string, not a protective type. `s[i]` is unchecked, `c_str()` goes stale after a change.
- `pmalloc::job`: tasks must not throw, a nested `parallel_for` can deadlock.

---

## 🧵 Thread pool

```cpp
#include "pmalloc_job.hpp"

std::vector<int> data(1000, 1);
pmalloc::ext::job::Tp pool;
pool.parallel_for(0, data.size(), [&](size_t i) noexcept { data[i] *= 2; });
```

Each iteration must write only its own data. The function must not throw. Do not call `parallel_for` from inside a pool task: it can deadlock.

---

## Architecture & Design Highlights

- **Segment-Based Slab Model:** Memory is partitioned into fixed 64 KB segments (`kSegmentSize`) aligned to their size boundary. Base segment addresses are resolved via an instantaneous bitwise mask `addr & ~(kSegmentSize - 1)`, completely eliminating hash tables and lookup trees.
- **Zero Synchronization on Fast Path:** Each thread owns its thread-local heap (`ThreadHeap`) through TLS (`TlsHeap`). Allocation and deallocation within the owning thread complete in a handful of assembly instructions with top-of-stack pointers kept hot in L1/L2 cache.
- **Lock-Free Remote Free:** Cross-thread deallocations push onto an atomic `remote_free` singly linked stack via `compare_exchange_weak` with `Release`/`Acquire` memory fences. The owning thread drains these nodes in bulk (`drain()`) whenever local freelists require replenishment.
- **Dynamic Hot-Cache for Large Blocks:** Allocations larger than 8 KB map to power-scaled cache buckets (`LargeBucket`) governed by a dynamic capacity cap (`bucket_cap(total)`). Repeated large buffers are recycled in-place without triggering kernel transitions or page table updates.

---

## 📊 Benchmarks

### jrsonnet (real program, Rust + C++ FFI)

Mean wall time, lower is better. Windows, hyperfine, 3 warmup runs, 30 runs (GraalVM: 50). All three binaries are built the same way.

| Script | pmalloc | mimalloc | system |
|---|---|---|---|
| strings | **496.2 ms** | 544.9 ms | 823.0 ms |
| objects | **217.0 ms** | 231.4 ms | 348.3 ms |
| recursion | **134.7 ms** | 141.3 ms | 229.9 ms |
| manifest | **457.1 ms** | 581.4 ms | 896.3 ms |
| GraalVM | **92.4 ms** | 99.1 ms | 132.1 ms |

### Microbenchmarks (clang-cl, median of 5, 4 threads)

Time in ms, lower is better. Measured with `kSmallMax = 2 KB`.

| Scenario | pmalloc | mimalloc | tcmalloc |
|---|---|---|---|
| pairs 32B x10M | **33.2** | 37.8 | 59.7 |
| pairs 1KB x5M | **16.9** | 24.0 | 31.3 |
| batch 100k x64B x50 | **21.7** | 27.9 | 95.5 |
| mixed 16..2KB x5M | 103.6 | 135.7 | **94.7** |
| mixed 16B..32KB x1M | 126.5 | 79.5 | **33.8** |
| live set 1..8KB | 441.0 | 13.0 | **9.5** |
| cross-thread free 2M | 86.4 | 55.7 | **55.2** |
| large 1MB x20k | 32.4 | 35.7 | **32.2** |

### mimalloc-bench (Linux / WSL2, 19 tests × 6 allocators)

Details, raw data and scripts are in [`bench/mimalloc-bench/`](bench/mimalloc-bench/README.md); full report in [`bench/mimalloc-bench/pm-local/REPORT.md`](bench/mimalloc-bench/pm-local/REPORT.md).

| Comparison (geomean, medians of 3 repeats) | Time, pm/other (<1 = pm faster) | RSS, pm/other (<1 = pm leaner) |
|---|---|---|
| pmalloc / jemalloc 5.4.0 | 1.125 | 1.079 |
| pmalloc / snmalloc 0.7.6 | 1.334 | 1.179 |
| pmalloc / mimalloc 2.5.2 | 1.355 | **0.550** |
| pmalloc / glibc 2.41 | **0.960** | 1.549 |
| pmalloc / Google tcmalloc `9bab4db5` | 0.615* | 1.061 |

<sub>* tcmalloc is anomalously slow on `xmalloc-testN`, `cache-thrashN`, `cache-scratchN`, `glibc-*`, `larsonN`; see the caveat in the report. Measurements are from WSL2 (Debian 13.5, Linux), not Windows. `pm` is plugged in via the LD_PRELOAD shim in `bench/mimalloc-bench/pm-local/`.</sub>

---

## Core C++ API

```cpp
#include "pmalloc_win.hpp"

void* p = pmalloc::pm_malloc(256);
void* z = pmalloc::pm_calloc(100, sizeof(int));
p = pmalloc::pm_realloc(p, 1024);
std::size_t n = pmalloc::pm_usable_size(p);
pmalloc::pm_free(p);
pmalloc::pm_free(z);
```

| Function | Behavior |
|---|---|
| `pm_malloc(size)` | Returns `nullptr` on system allocation failure. `size == 0` returns a valid unique pointer. Default 16-byte alignment (`kAlign`). |
| `pm_calloc(n, size)` | Zero-initialized memory block. Arithmetic overflow of `n * size` returns `nullptr`. Bypasses `memset` on fresh pages direct from OS. |
| `pm_realloc(p, size)` | `p == nullptr` behaves identically to `pm_malloc`. `size == 0` frees memory and returns `nullptr`. If requested size fits the existing slab class, returns `p` unchanged. |
| `pm_free(p)` | Safely handles `nullptr`. Callable cross-thread without lock contention. |
| `pm_usable_size(p)` | Returns total usable capacity of the block up to segment or slot boundary. |

All API functions are `noexcept`.

---

## Aligned Allocations

```cpp
void* p = pmalloc::pm_malloc_aligned(4096, 128);
pmalloc::pm_free(p);
```

- Alignment must be a non-zero integer power of two; `0` and non-powers of two return `nullptr`. Alignments $\le$ `kAlign` (16 bytes) route directly to `pm_malloc`.
- `large_alloc` supports alignments up to 32768 bytes (`offset < kSegmentSize`); larger alignments return `nullptr`.
- Deallocate with standard `pm_free(p)`. `pm_free_aligned` is exported for API parity.

---

## C++ STL Allocator

```cpp
#include <vector>
#include <unordered_map>
#include "pmalloc_win.hpp"

std::vector<int, pmalloc::pmallocator_cpp<int>> v;
v.reserve(1000);

using Map = std::unordered_map<
    int, float, std::hash<int>, std::equal_to<int>,
    pmalloc::pmallocator_cpp<std::pair<const int, float>>>;
Map m;
```

Stateless allocator where all instances compare equal. Types requiring `alignof(T) > kAlign` automatically dispatch through `pm_malloc_aligned`. Throws `std::bad_alloc` when allocation fails.

---

## Memory Reclaim & Trimming

```cpp
pmalloc::pm_collect();
pmalloc::pm_large_trim();
pmalloc::pm_large_release();
```

- **`pm_collect()`** — Scans calling thread's heap, releases empty 64 KB segments back to Windows via `VirtualFree`, and invokes `pm_large_trim()`.
- **`pm_large_trim()`** — Traverses the large cache buckets and hints `MEM_RESET` on idle pages. Keeps virtual address ranges pooled while discarding resident physical RAM frames.
- **`pm_large_release()`** — Globally purges all cached large segment allocations across all buckets.

Call `pm_collect()` during frame transitions, scene changes, or background idle loops. Avoid invoking it inside the core render loop.

---

## Global `operator new`/`delete` Override (C++)

Paste this implementation into exactly one translation unit (`.cpp`) in your application:

```cpp
#include <new>
#include "pmalloc_win.hpp"

void* operator new(std::size_t n) {
    void* p = pmalloc::pm_malloc(n);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    void* p = pmalloc::pm_malloc_aligned(n, static_cast<std::size_t>(a));
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n, std::align_val_t a) { return operator new(n, a); }

void operator delete(void* p) noexcept { pmalloc::pm_free(p); }
void operator delete[](void* p) noexcept { pmalloc::pm_free(p); }
void operator delete(void* p, std::size_t) noexcept { pmalloc::pm_free(p); }
void operator delete[](void* p, std::size_t) noexcept { pmalloc::pm_free(p); }
void operator delete(void* p, std::align_val_t) noexcept { pmalloc::pm_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { pmalloc::pm_free(p); }
```

---

## Usage as Global Allocator in Rust

### 1. C FFI Wrapper (`cpp/pmalloc_allocator.cpp`)

```cpp
#include <cstddef>
#include <cstring>
#if defined(_WIN32)
    #include "pmalloc_win.hpp"
#else
    #include "pmalloc_posix.hpp"
#endif

extern "C" {

void* pm_c_alloc(size_t size, size_t align) {
    if (align <= pmalloc::kAlign) {
        return pmalloc::pm_malloc(size);
    } else {
        return pmalloc::pm_malloc_aligned(size, align);
    }
}

void pm_c_dealloc(void* ptr, size_t size, size_t align) {
    (void)size;
    (void)align;
    pmalloc::pm_free(ptr);
}

void* pm_c_realloc(void* ptr, size_t old_size, size_t new_size, size_t align) {
    if (align <= pmalloc::kAlign) {
        return pmalloc::pm_realloc(ptr, new_size);
    }
    void* p = pmalloc::pm_malloc_aligned(new_size, align);
    if (p) {
        std::memcpy(p, ptr, old_size < new_size ? old_size : new_size);
        pmalloc::pm_free(ptr);
    }
    return p;
}

void pm_c_stats() {
    auto s = pmalloc::pm_stats();
    // emit telemetry if needed
}

}
```

### 2. Compilation via `build.rs`

Declare `cc` in your `Cargo.toml`:
```toml
[build-dependencies]
cc = "1.0"
```

Configure `build.rs`:
```rust
fn main() {
    println!("cargo:rerun-if-changed=cpp/pmalloc_allocator.cpp");
    println!("cargo:rerun-if-changed=cpp/pmalloc_win.hpp");

    cc::Build::new()
        .cpp(true)
        .std("c++20")
        .opt_level(3)
        .file("cpp/pmalloc_allocator.cpp")
        .compile("pmalloc");
}
```

### 3. Registering `#[global_allocator]` in Rust

```rust
use std::alloc::{GlobalAlloc, Layout};

#[link(name = "pmalloc", kind = "static")]
unsafe extern "C" {
    fn pm_c_alloc(size: usize, align: usize) -> *mut u8;
    fn pm_c_dealloc(ptr: *mut u8, size: usize, align: usize);
    fn pm_c_realloc(ptr: *mut u8, old_size: usize, new_size: usize, align: usize) -> *mut u8;
    fn pm_c_stats();
}

pub struct PahomAllocator;

impl PahomAllocator {
    pub fn print_stats() {
        unsafe { pm_c_stats() };
    }
}

unsafe impl GlobalAlloc for PahomAllocator {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        unsafe { pm_c_alloc(layout.size(), layout.align()) }
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        unsafe { pm_c_dealloc(ptr, layout.size(), layout.align()) }
    }

    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        unsafe { pm_c_realloc(ptr, layout.size(), new_size, layout.align()) }
    }
}

#[global_allocator]
static GLOBAL: PahomAllocator = PahomAllocator;
```

---

## Constraints & Usage Rules

- **Strict Arena Isolation:** Only pass pointers originating from `pmalloc` into `pm_free`. Supplying pointers from foreign allocators (e.g., CRT `malloc`) is undefined behavior: it may be silently ignored or crash.
- **Slab Boundary:** Requests $\le$ `kSmallMax` (8 KB) map to uniform slab classes stepped by `kAlign` (16 bytes, 512 classes). Allocations exceeding 8 KB transition to dynamic large-bucket recycling.
- **Thread Lifetime & Segment Adoption:** Dying threads flush segments retaining live allocations into atomic global storage `g_abandoned`. Active threads absorb (`adopt_abandoned`) these segments seamlessly on demand without memory leaks.

---

## Configuration Reference

Tunable parameters are exposed as compile-time constants in the header file:

| Constant | Value | Description |
|---|---|---|
| `kSegmentSize` | 64 KB | Slab segment allocation granularity |
| `kAlign` | 16 bytes | Fundamental alignment quantum and slab step size |
| `kSmallMax` | 8 KB | Maximum threshold for small slab allocations |
| `kNumClasses` | 512 | Total slab size class bins |
| `kLargeBuckets` | 80 | Quantized large block cache buckets |
| `kLargeCacheMax` | 64 MB | Upper memory bound for cached large segments |
| `kLargeHotBudget` | 16 MB | Active memory ceiling prior to `MEM_RESET` trimming |
| `kLargeBucketBudget` | 4 MB | Memory budget cap per individual large bucket |
| `kLargePerBucketMax` | 512 | Maximum cached segment instances allowed in one bucket |
