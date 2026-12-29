// C++ reference half of `benches/bench_str.rs`: the `MEMORY & STRINGS` section of
// `bench_str.cpp` (`std::string` vs `str::string`) built against repo `src/strfast.hpp`.
//
// `cargo bench --bench bench_str` compiles and runs this file automatically (if a
// C++ compiler is available) and prints a combined C++/Rust table. Set
// `STRFAST_CPP_CXX` to pick a compiler or `STRFAST_BENCH_NO_CPP=1` to skip it.
// The `sso-low` cargo feature also defines `SSO_LOW` here.
//
// Standalone (from this directory):
//   clang-cl /EHsc /O2 /std:c++20 /arch:AVX2 /DNDEBUG /I ..\..\..\src bench_str.cpp /Febench_str_cpp.exe /link advapi32.lib
//   bench_str_cpp.exe           # original table
//   bench_str_cpp.exe --csv     # machine-readable rows consumed by `cargo bench`

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "strfast.hpp"

namespace {

volatile uint64_t g_sink = 0;

template <typename T> inline void do_not_optimize(const T &value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
  asm volatile("" : : "g"(value) : "memory");
#else
  g_sink ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&value));
#endif
}

using Clock = std::chrono::steady_clock;

// Mirrors measure_ns() in bench_str.cpp: warm-up + median of 7 rounds.
template <typename Fn>
double measure_ns(size_t iters, Fn &&fn, int rounds = 7) {
  fn();

  std::array<double, 16> samples{};
  const int n = std::min(rounds, static_cast<int>(samples.size()));
  for (int r = 0; r < n; ++r) {
    const auto t0 = Clock::now();
    for (size_t i = 0; i < iters; ++i) {
      fn();
    }
    const auto t1 = Clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    samples[static_cast<size_t>(r)] = ns / static_cast<double>(iters);
  }
  std::sort(samples.begin(), samples.begin() + n);
  return samples[static_cast<size_t>(n / 2)];
}

std::string make_payload(size_t n, uint32_t seed = 0x12345678u) {
  std::string s(n, ' ');
  uint32_t x = seed;
  for (size_t i = 0; i < n; ++i) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s[i] = static_cast<char>('a' + (x % 24));
  }
  return s;
}

template <typename S> void run_ctor_bench(const char *src, size_t len) {
  S s(src, len);
  do_not_optimize(s.data());
  g_sink ^= s.size();
}

template <typename S> void run_copy_bench(const S &src) {
  S copy(src);
  do_not_optimize(copy.data());
  g_sink ^= copy.size();
}

template <typename S> void run_append_chars(size_t count) {
  S s;
  for (size_t i = 0; i < count; ++i) {
    s += static_cast<char>('a' + (i & 15));
  }
  do_not_optimize(s.data());
  g_sink ^= s.size();
}

template <typename S>
void run_append_chunks(const char *chunk, size_t chunk_len, size_t chunks,
                       bool pre_reserve) {
  S s;
  if (pre_reserve) {
    s.reserve(chunk_len * chunks);
  }
  for (size_t i = 0; i < chunks; ++i) {
    s.append(chunk, chunk_len);
  }
  do_not_optimize(s.data());
  g_sink ^= s.size();
}

template <typename S>
void run_churn_batch(const std::string &pool,
                     const std::vector<size_t> &sizes) {
  std::vector<S> v;
  v.reserve(sizes.size());
  for (size_t sz : sizes) {
    v.emplace_back(pool.data(), sz);
  }
  do_not_optimize(v.data());
  g_sink ^= v.back().size();
}

struct Row {
  const char *name;
  double std_ns;
  double str_ns;
  double bytes_per_op;
};

std::vector<Row> g_rows;

void add_row(const char *name, double std_ns, double str_ns,
             double bytes_per_op = 0.0) {
  g_rows.push_back({name, std_ns, str_ns, bytes_per_op});
}

// Exact port of bench_memory_and_strings() from bench_str.cpp.
void bench_memory_and_strings() {
  const std::string data4k = make_payload(4096);
  const std::string chunk64 = make_payload(64, 0xCAFEBABEu);

  {
    const double t_std = measure_ns(
        200000, [&] { run_ctor_bench<std::string>(data4k.data(), 32); });
    const double t_str = measure_ns(
        200000, [&] { run_ctor_bench<str::string>(data4k.data(), 32); });
    add_row("ctor_32B (str SSO)", t_std, t_str);
  }
  {
    const double t_std = measure_ns(
        200000, [&] { run_ctor_bench<std::string>(data4k.data(), 100); });
    const double t_str = measure_ns(
        200000, [&] { run_ctor_bench<str::string>(data4k.data(), 100); });
    add_row("ctor_100B (str SSO)", t_std, t_str);
  }
  {
    const double t_std = measure_ns(
        100000, [&] { run_ctor_bench<std::string>(data4k.data(), 512); });
    const double t_str = measure_ns(
        100000, [&] { run_ctor_bench<str::string>(data4k.data(), 512); });
    add_row("ctor_512B (heap)", t_std, t_str);
  }
  {
    const double t_std = measure_ns(
        50000, [&] { run_ctor_bench<std::string>(data4k.data(), 4096); });
    const double t_str = measure_ns(
        50000, [&] { run_ctor_bench<str::string>(data4k.data(), 4096); });
    add_row("ctor_4KB (heap)", t_std, t_str);
  }
  {
    const std::string src_std(data4k.data(), 1024);
    const str::string src_str(data4k.data(), 1024);
    const double t_std = measure_ns(100000, [&] { run_copy_bench(src_std); });
    const double t_str = measure_ns(100000, [&] { run_copy_bench(src_str); });
    add_row("copy_1KB (heap)", t_std, t_str);
  }
  {
    std::string dst_std;
    str::string dst_str;
    dst_std.reserve(512);
    dst_str.reserve(512);
    const double t_std = measure_ns(200000, [&] {
      dst_std.assign(data4k.data(), 512);
      do_not_optimize(dst_std.data());
    });
    const double t_str = measure_ns(200000, [&] {
      dst_str.assign(data4k.data(), 512);
      do_not_optimize(dst_str.data());
    });
    add_row("assign_512B (reused)", t_std, t_str);
  }
  {
    const double t_std =
        measure_ns(10000, [&] { run_append_chars<std::string>(4096); });
    const double t_str =
        measure_ns(10000, [&] { run_append_chars<str::string>(4096); });
    add_row("append_char_x4096", t_std, t_str);
  }
  {
    const double t_std = measure_ns(5000, [&] {
      run_append_chunks<std::string>(chunk64.data(), 64, 1024, false);
    });
    const double t_str = measure_ns(5000, [&] {
      run_append_chunks<str::string>(chunk64.data(), 64, 1024, false);
    });
    add_row("append_64KB (grow)", t_std, t_str, 65536.0);
  }
  {
    const double t_std = measure_ns(10000, [&] {
      run_append_chunks<std::string>(chunk64.data(), 64, 1024, true);
    });
    const double t_str = measure_ns(10000, [&] {
      run_append_chunks<str::string>(chunk64.data(), 64, 1024, true);
    });
    add_row("append_64KB (reserved)", t_std, t_str, 65536.0);
  }
  {
    std::vector<size_t> sizes(1024);
    uint32_t x = 0x9E3779B9u;
    for (size_t &sz : sizes) {
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      sz = 24 + (x % 2000);
    }
    const double t_std =
        measure_ns(500, [&] { run_churn_batch<std::string>(data4k, sizes); });
    const double t_str =
        measure_ns(500, [&] { run_churn_batch<str::string>(data4k, sizes); });
    add_row("alloc_churn_1024_mixed", t_std, t_str);
  }
}

void print_row(const char *name, double base_ns, double fast_ns,
               double bytes_per_op) {
  const double ratio = base_ns / fast_ns;
  if (bytes_per_op > 0.0) {
    const double base_gb = bytes_per_op / base_ns;
    const double fast_gb = bytes_per_op / fast_ns;
    std::printf("%-28s %10.1f ns %10.1f ns %8.2fx  (%.2f vs %.2f GB/s)\n",
                name, base_ns, fast_ns, ratio, base_gb, fast_gb);
  } else {
    std::printf("%-28s %10.1f ns %10.1f ns %8.2fx\n", name, base_ns,
                fast_ns, ratio);
  }
}

} // namespace

int main(int argc, char **argv) {
  const bool csv = argc > 1 && std::strcmp(argv[1], "--csv") == 0;
  bench_memory_and_strings();

  if (csv) {
    std::printf("name,std_ns,str_ns,bytes\n");
    for (const Row &r : g_rows) {
      std::printf("%s,%.6f,%.6f,%.1f\n", r.name, r.std_ns, r.str_ns,
                  r.bytes_per_op);
    }
    return 0;
  }

#if defined(__AVX2__)
  std::printf("SIMD: AVX2 | STR_SSO_CAP: %d\n", STR_SSO_CAP);
#else
  std::printf("SIMD: SSE2 | STR_SSO_CAP: %d\n", STR_SSO_CAP);
#endif
  std::printf("\n=== MEMORY & STRINGS ===\n");
  std::printf("%-28s %13s %13s %10s\n", "benchmark", "std::string",
              "str::string", "speedup");
  std::printf("%-28s %13s %13s %10s\n",
              "----------------------------", "-------------",
              "-------------", "----------");
  for (const Row &r : g_rows) {
    print_row(r.name, r.std_ns, r.str_ns, r.bytes_per_op);
  }
  std::printf("\n[sink=%llu]\n",
              static_cast<unsigned long long>(g_sink));
  return 0;
}
