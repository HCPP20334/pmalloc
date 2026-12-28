// pmalloc_bench.cpp — Cross-platform global benchmark (pmalloc vs CRT)
#ifdef _WIN32
#include "pmalloc_win.hpp"
#else
#include "pmalloc_posix.hpp"
#endif

#if __has_include("strfast.hpp")
#include "strfast.hpp"
#define HAS_STRFAST 1
#else
#define HAS_STRFAST 0
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <latch>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

#ifdef _MSC_VER
#define PM_NOINLINE __declspec(noinline)
#else
#define PM_NOINLINE [[gnu::noinline]]
#endif

using cl = std::chrono::steady_clock;
static double secs(cl::time_point a) {
  return std::chrono::duration<double>(cl::now() - a).count();
}

static inline uint64_t xorshift64(uint64_t &s) noexcept {
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}

using pm_str =
    std::basic_string<char, std::char_traits<char>, pmalloc::pmallocator_cpp<char>>;

template <typename K, typename V>
using pm_umap = std::unordered_map<
    K, V, std::hash<K>, std::equal_to<K>,
    pmalloc::pmallocator_cpp<std::pair<const K, V>>>;

using pm_std_vec = std::vector<int, pmalloc::pmallocator_cpp<int>>;

// ---------- 1 & 2. Raw Small / Medium (batch alloc + free) ----------
template <bool UsePm>
PM_NOINLINE size_t bench_raw(int rounds, int batch, size_t min_sz, size_t max_sz) {
  std::vector<void *> ptrs(static_cast<size_t>(batch));
  uint64_t rng = 0x123456789ABCDEF0ULL ^ (min_sz * 31);
  const size_t span = max_sz - min_sz + 1;
  size_t sink = 0;

  for (int r = 0; r < rounds; ++r) {
    for (int i = 0; i < batch; ++i) {
      size_t sz = min_sz + (static_cast<size_t>(xorshift64(rng)) % span);
      void *p = UsePm ? pmalloc::pm_malloc(sz) : std::malloc(sz);
      static_cast<char *>(p)[0] = static_cast<char>(i);
      static_cast<char *>(p)[sz - 1] = static_cast<char>(r);
      ptrs[static_cast<size_t>(i)] = p;
    }
    // Освобождаем вперемешку (шаг 7 взаимно прост со степенью двойки)
    for (int i = 0; i < batch; ++i) {
      void *p = ptrs[static_cast<size_t>((i * 7) % batch)];
      sink += static_cast<unsigned char>(static_cast<char *>(p)[0]);
      if constexpr (UsePm)
        pmalloc::pm_free(p);
      else
        std::free(p);
    }
  }
  return sink;
}

// ---------- 3. Raw Large (32 KB .. 4 MB, кэш крупных блоков) ----------
template <bool UsePm>
PM_NOINLINE size_t bench_large(int iters) {
  static constexpr size_t sizes[] = {
      32 * 1024, 64 * 1024, 128 * 1024, 256 * 1024,
      512 * 1024, 1024 * 1024, 2 * 1024 * 1024, 4 * 1024 * 1024};
  size_t sink = 0;
  for (int i = 0; i < iters; ++i) {
    size_t sz = sizes[i & 7];
    void *p = UsePm ? pmalloc::pm_malloc(sz) : std::malloc(sz);
    if (!p) continue;
    // volatile на pointee + читаем другой байт, чтобы clang не свернул CRT-ветку
    volatile char *vp = static_cast<volatile char *>(p);
    vp[0]      = static_cast<char>(i);
    vp[sz / 2] = static_cast<char>(i ^ 0x5A);
    sink += static_cast<unsigned char>(vp[sz / 2]);
    if constexpr (UsePm)
      pmalloc::pm_free(p);
    else
      std::free(p);
  }
  return sink;
}

// ---------- 4. Cross-Thread Remote Free (Producer -> Consumer) ----------
template <bool UsePm>
PM_NOINLINE size_t bench_remote_free(int pairs, int iters_per_pair) {
  constexpr int kBatch = 1024;
  std::atomic<size_t> sink{0};
  std::vector<std::thread> th;
  th.reserve(static_cast<size_t>(pairs) * 2);

  for (int p = 0; p < pairs; ++p) {
    struct Shared {
      std::vector<void *> buf;
      std::atomic<int> state{0}; // 0 = producer fills, 1 = consumer frees
    };
    auto sh = std::make_shared<Shared>();
    sh->buf.resize(kBatch);
    const int rounds = iters_per_pair / kBatch;

    th.emplace_back([sh, rounds] {
      for (int r = 0; r < rounds; ++r) {
        while (sh->state.load(std::memory_order_acquire) != 0)
          std::this_thread::yield();
        for (int i = 0; i < kBatch; ++i) {
          size_t sz = 32 + ((i * 17) & 511);
          void *ptr = UsePm ? pmalloc::pm_malloc(sz) : std::malloc(sz);
          static_cast<char *>(ptr)[0] = static_cast<char>(i);
          sh->buf[static_cast<size_t>(i)] = ptr;
        }
        sh->state.store(1, std::memory_order_release);
      }
    });

    th.emplace_back([sh, rounds, &sink] {
      size_t local = 0;
      for (int r = 0; r < rounds; ++r) {
        while (sh->state.load(std::memory_order_acquire) != 1)
          std::this_thread::yield();
        for (int i = 0; i < kBatch; ++i) {
          void *ptr = sh->buf[static_cast<size_t>(i)];
          local += static_cast<unsigned char>(static_cast<char *>(ptr)[0]);
          if constexpr (UsePm)
            pmalloc::pm_free(ptr);
          else
            std::free(ptr);
        }
        sh->state.store(0, std::memory_order_release);
      }
      sink.fetch_add(local, std::memory_order_relaxed);
    });
  }

  for (auto &t : th) t.join();
  return sink.load();
}

// ---------- 5. std::string / str::string (heap, forced) ----------
template <typename S>
PM_NOINLINE size_t bench_str(int iters) {
  size_t sink = 0;
  for (int i = 0; i < iters; ++i) {
    S s;
    s.reserve(128 + (i & 255));
    s += "payload_to_bypass_sso_and_force_real_heap_allocation_12345";
    sink += static_cast<unsigned char>(s[s.size() - 1]);
  }
  return sink;
}

// ---------- 5b. str SSO (short, no reserve) ----------
template <typename S>
PM_NOINLINE size_t bench_str_sso(int iters) {
  size_t sink = 0;
  for (int i = 0; i < iters; ++i) {
    S s;
    s += "hello";
    s += static_cast<char>('0' + (i & 7));
    // volatile-read через pointee — clang не свернёт в константу
    const volatile char *vp = s.data();
    sink += static_cast<unsigned char>(vp[s.size() - 1]);
  }
  return sink;
}

// ---------- 6. unordered_map ----------
template <typename MapT>
PM_NOINLINE size_t bench_umap(int rounds, int count) {
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    MapT m;
    for (int i = 0; i < count; ++i) m.emplace(i, i * 3 + r);
    for (int i = 0; i < count; i += 2) {
      sink += static_cast<size_t>(m[i]);
      m.erase(i);
    }
  }
  return sink;
}

// ---------- 7. pmalloc::vec vs std::vector ----------
PM_NOINLINE size_t bench_pm_vec(int rounds, int count) {
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    pmalloc::vec<int> v;
    for (int i = 0; i < count; ++i) v.push(i + r);
    for (int i = 0; i < count; i += 16) sink += static_cast<size_t>(v[i]);
  }
  return sink;
}

PM_NOINLINE size_t bench_std_vec(int rounds, int count) {
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    std::vector<int> v;
    for (int i = 0; i < count; ++i) v.push_back(i + r);
    for (int i = 0; i < count; i += 16)
      sink += static_cast<size_t>(v[static_cast<size_t>(i)]);
  }
  return sink;
}

// ---------- 7b. std::vector на pmalloc (изолирует аллокатор) ----------
PM_NOINLINE size_t bench_std_vec_pm(int rounds, int count) {
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    pm_std_vec v;
    for (int i = 0; i < count; ++i) v.push_back(i + r);
    for (int i = 0; i < count; i += 16)
      sink += static_cast<size_t>(v[static_cast<size_t>(i)]);
  }
  return sink;
}

// ---------- 7c. arr_t vs std::array (alignment vs bounds-check) ----------
template <typename A>
PM_NOINLINE size_t bench_arr(A &a, int rounds) {
  using T = std::remove_cv_t<std::remove_reference_t<decltype(a[0])>>;
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    for (size_t i = 0; i < a.size(); ++i)
      a[i] = static_cast<T>(i + r);
    for (size_t i = 0; i < a.size(); i += 16)
      sink += static_cast<size_t>(a[i]);
  }
  return sink;
}

// ---------- 8. pmalloc::pptr vs std::shared_ptr ----------
struct DummyObj {
  uint64_t a, b, c, d;
};

PM_NOINLINE size_t bench_pptr(int rounds, int batch) {
  std::vector<pmalloc::pptr::handle<DummyObj>> hs(static_cast<size_t>(batch));
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    for (int i = 0; i < batch; ++i)
      hs[static_cast<size_t>(i)] = pmalloc::pptr::ptr<DummyObj>(
          static_cast<uint64_t>(i), static_cast<uint64_t>(r), 3ULL, 4ULL);
    for (int i = 0; i < batch; ++i) {
      sink += hs[static_cast<size_t>(i)]->a;
      pmalloc::pptr::del(hs[static_cast<size_t>(i)]);
    }
  }
  pmalloc::pptr::flush_garbage();
  return sink;
}

PM_NOINLINE size_t bench_shared_ptr(int rounds, int batch) {
  std::vector<std::shared_ptr<DummyObj>> hs(static_cast<size_t>(batch));
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    for (int i = 0; i < batch; ++i)
      hs[static_cast<size_t>(i)] = std::make_shared<DummyObj>(
          DummyObj{static_cast<uint64_t>(i), static_cast<uint64_t>(r), 3ULL, 4ULL});
    for (int i = 0; i < batch; ++i) {
      sink += hs[static_cast<size_t>(i)]->a;
      hs[static_cast<size_t>(i)].reset();
    }
  }
  return sink;
}

// ---------- 8b. shared_ptr на pmalloc (изолирует аллокатор) ----------
PM_NOINLINE size_t bench_shared_ptr_pm(int rounds, int batch) {
  std::vector<std::shared_ptr<DummyObj>> hs(static_cast<size_t>(batch));
  size_t sink = 0;
  for (int r = 0; r < rounds; ++r) {
    for (int i = 0; i < batch; ++i)
      hs[static_cast<size_t>(i)] = std::allocate_shared<DummyObj>(
          pmalloc::pmallocator_cpp<DummyObj>{},
          DummyObj{static_cast<uint64_t>(i), static_cast<uint64_t>(r), 3ULL, 4ULL});
    for (int i = 0; i < batch; ++i) {
      sink += hs[static_cast<size_t>(i)]->a;
      hs[static_cast<size_t>(i)].reset();
    }
  }
  return sink;
}

// ---------- 9. mixed_fill (1 GB) ----------
template <typename S>
PM_NOINLINE size_t bench_mixed_fill(size_t total_bytes = 1ULL << 30,
                                    size_t reads = 1'000'000) {
  static constexpr size_t kMaxChunk = 4096;
  char chunk[kMaxChunk];
  for (size_t i = 0; i < kMaxChunk; ++i)
    chunk[i] = static_cast<char>((i * 31 + 17) & 0xFF);

  S s;
  s.reserve(total_bytes);

  uint64_t rng = 0x9E3779B97F4A7C15ULL;
  while (s.size() < total_bytes) {
    size_t len = 64 + (static_cast<size_t>(xorshift64(rng)) & (kMaxChunk - 65));
    size_t rem = total_bytes - s.size();
    if (len > rem) len = rem;
    s.append(chunk, len);
  }

  const char *p = s.data();
  const size_t mask = total_bytes - 1;
  size_t sink = 0;
  for (size_t i = 0; i < reads; ++i) {
    size_t off = static_cast<size_t>(xorshift64(rng)) & mask;
    sink += static_cast<unsigned char>(p[off]);
  }
  return sink;
}

// ---------- Runner & Harness ----------
template <typename Fn>
std::pair<double, size_t> run_mt(int threads, Fn &&work) {
  std::latch ready(threads), start(1);
  std::atomic<size_t> total{0};
  std::vector<std::thread> th;
  th.reserve(static_cast<size_t>(threads));
  for (int t = 0; t < threads; ++t) {
    th.emplace_back([&] {
      ready.count_down();
      start.wait();
      total.fetch_add(work(), std::memory_order_relaxed);
    });
  }
  ready.wait();
  auto c0 = cl::now();
  start.count_down();
  for (auto &x : th) x.join();
  return {secs(c0), total.load()};
}

struct Contender {
  const char *name;
  std::function<double(size_t &)> run;
  std::vector<double> t;
};

template <typename F>
static double timed(F &&f, size_t &sink) {
  auto a = cl::now();
  sink += f();
  return secs(a);
}

static void compare(const char *label, std::vector<Contender> &cs, int reps = 7) {
  size_t sink = 0;
  for (auto &c : cs) c.run(sink); // warmup
  for (int r = 0; r < reps; ++r) {
    for (size_t k = 0; k < cs.size(); ++k) {
      auto &c = cs[(k + static_cast<size_t>(r)) % cs.size()];
      c.t.push_back(c.run(sink));
    }
  }
  for (auto &c : cs) std::sort(c.t.begin(), c.t.end());
  const double base = cs[0].t[static_cast<size_t>(reps / 2)];
  std::printf("%s\n", label);
  for (auto &c : cs) {
    double med = c.t[static_cast<size_t>(reps / 2)];
    if (med < 1e-5 && base < 1e-5) {
      std::printf("  %-18s median %7.4f s  (min %.4f, max %.4f)  <timer resolution>\n",
                  c.name, med, c.t.front(), c.t.back());
    } else if (med <= base) {
      std::printf("  %-18s median %7.4f s  (min %.4f, max %.4f)  %.2fx faster\n",
                  c.name, med, c.t.front(), c.t.back(), base / med);
    } else {
      std::printf("  %-18s median %7.4f s  (min %.4f, max %.4f)  %.2fx slower\n",
                  c.name, med, c.t.front(), c.t.back(), med / base);
    }
  }
  std::printf("  (sink=%zu)\n\n", sink);
}

int main() {
  const unsigned hw = std::thread::hardware_concurrency();
  const int threads = hw >= 8 ? 8 : (hw >= 2 ? static_cast<int>(hw) : 2);

  std::printf("=== pmalloc Global Benchmark (threads=%d, platform=%s) ===\n\n",
              threads,
#ifdef _WIN32
              "Windows"
#else
              "POSIX"
#endif
  );

  // 1. Raw Small [1T & MT]
  {
    std::vector<Contender> c{
        {"pmalloc", [](size_t &s) { return timed([] { return bench_raw<true>(2000, 1024, 16, 512); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_raw<false>(2000, 1024, 16, 512); }, s); }, {}}};
    compare("[1T] Raw Small (16..512 B, 2M ops)", c);
  }
  {
    std::vector<Contender> c{
        {"pmalloc", [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_raw<true>(1000, 1024, 16, 512); }); s += k; return t; }, {}},
        {"crt",     [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_raw<false>(1000, 1024, 16, 512); }); s += k; return t; }, {}}};
    compare("[MT] Raw Small (16..512 B)", c);
  }

  // 2. Raw Medium [1T & MT]
  {
    std::vector<Contender> c{
        {"pmalloc", [](size_t &s) { return timed([] { return bench_raw<true>(500, 512, 1024, 8192); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_raw<false>(500, 512, 1024, 8192); }, s); }, {}}};
    compare("[1T] Raw Medium (1..8 KB, 256K ops)", c);
  }
  {
    std::vector<Contender> c{
        {"pmalloc", [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_raw<true>(250, 512, 1024, 8192); }); s += k; return t; }, {}},
        {"crt",     [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_raw<false>(250, 512, 1024, 8192); }); s += k; return t; }, {}}};
    compare("[MT] Raw Medium (1..8 KB)", c);
  }

  // 3. Raw Large [1T]
  {
    std::vector<Contender> c{
        {"pmalloc", [](size_t &s) { return timed([] { return bench_large<true>(4000); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_large<false>(4000); }, s); }, {}}};
    compare("[1T] Raw Large (32 KB..4 MB, 4K ops)", c);
  }

  // 4. Cross-Thread Remote Free
  {
    const int pairs = std::max(1, threads / 2);
    std::vector<Contender> c{
        {"pmalloc", [&](size_t &s) { return timed([&] { return bench_remote_free<true>(pairs, 256 * 1024); }, s); }, {}},
        {"crt",     [&](size_t &s) { return timed([&] { return bench_remote_free<false>(pairs, 256 * 1024); }, s); }, {}}};
    compare("[MT] Cross-Thread Remote Free", c, 5);
  }

  // 5. std::string (heap, forced)
  {
    std::vector<Contender> c{
        {"pm_str",  [](size_t &s) { return timed([] { return bench_str<pm_str>(3'000'000); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_str<std::string>(3'000'000); }, s); }, {}}
#if HAS_STRFAST
        , {"ptype::str", [](size_t &s) { return timed([] { return bench_str<str::string>(3'000'000); }, s); }, {}}
#endif
    };
    compare("[1T] std::string heap (3M ops)", c);
  }
  {
    std::vector<Contender> c{
        {"pm_str",  [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_str<pm_str>(1'500'000); }); s += k; return t; }, {}},
        {"crt",     [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_str<std::string>(1'500'000); }); s += k; return t; }, {}}
#if HAS_STRFAST
        , {"ptype::str", [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_str<str::string>(1'500'000); }); s += k; return t; }, {}}
#endif
    };
    compare("[MT] std::string heap", c);
  }

  // 5b. str SSO (short, no reserve)
  {
    std::vector<Contender> c{
        {"pm_str",  [](size_t &s) { return timed([] { return bench_str_sso<pm_str>(3'000'000); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_str_sso<std::string>(3'000'000); }, s); }, {}}
#if HAS_STRFAST
        , {"ptype::str", [](size_t &s) { return timed([] { return bench_str_sso<str::string>(3'000'000); }, s); }, {}}
#endif
    };
    compare("[1T] str SSO (short, no reserve)", c);
  }

  // 6. unordered_map [1T & MT]
  {
    std::vector<Contender> c{
        {"pmalloc", [](size_t &s) { return timed([] { return bench_umap<pm_umap<int, int>>(15, 100'000); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_umap<std::unordered_map<int, int>>(15, 100'000); }, s); }, {}}};
    compare("[1T] unordered_map", c);
  }
  {
    std::vector<Contender> c{
        {"pmalloc", [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_umap<pm_umap<int, int>>(8, 100'000); }); s += k; return t; }, {}},
        {"crt",     [&](size_t &s) { auto [t, k] = run_mt(threads, [] { return bench_umap<std::unordered_map<int, int>>(8, 100'000); }); s += k; return t; }, {}}};
    compare("[MT] unordered_map", c);
  }

  // 7. pmalloc::vec vs std::vector (container vs allocator)
  {
    std::vector<Contender> c{
        {"pm::vec",          [](size_t &s) { return timed([] { return bench_pm_vec(500, 100'000); }, s); }, {}},
        {"std::vector+pm",   [](size_t &s) { return timed([] { return bench_std_vec_pm(500, 100'000); }, s); }, {}},
        {"std::vector+crt",  [](size_t &s) { return timed([] { return bench_std_vec(500, 100'000); }, s); }, {}}};
    compare("[1T] vec: container vs allocator", c);
  }

  // 7b. arr_t vs std::array (4 MB, alignment vs bounds-check)
  {
    static pmalloc::arr<int, 1u << 20>           a1;  // alignas(64) + bounds-check
    static std::array<int, 1u << 20>             a2;  // default alignment, no check
    alignas(64) static std::array<int, 1u << 20> a3;  // alignas(64), no check
    std::vector<Contender> c{
        {"arr_t",              [&](size_t &s) { return timed([&] { return bench_arr(a1, 50); }, s); }, {}},
        {"std::array",         [&](size_t &s) { return timed([&] { return bench_arr(a2, 50); }, s); }, {}},
        {"std::array<align64>",[&](size_t &s) { return timed([&] { return bench_arr(a3, 50); }, s); }, {}}};
    compare("[1T] arr_t vs std::array (4 MB)", c);
  }

  // 8. pmalloc::pptr vs std::shared_ptr (mechanism vs allocator)
  {
    std::vector<Contender> c{
        {"pm::pptr",         [](size_t &s) { return timed([] { return bench_pptr(1000, 1024); }, s); }, {}},
        {"shared_ptr+pm",    [](size_t &s) { return timed([] { return bench_shared_ptr_pm(1000, 1024); }, s); }, {}},
        {"shared_ptr+crt",   [](size_t &s) { return timed([] { return bench_shared_ptr(1000, 1024); }, s); }, {}}};
    compare("[1T] pptr: mechanism vs allocator (1M ops)", c);
  }

  // 9. mixed_fill (1 GB)
  {
    std::vector<Contender> c{
        {"pm_str",  [](size_t &s) { return timed([] { return bench_mixed_fill<pm_str>(); }, s); }, {}},
        {"crt",     [](size_t &s) { return timed([] { return bench_mixed_fill<std::string>(); }, s); }, {}}
#if HAS_STRFAST
        , {"ptype::str", [](size_t &s) { return timed([] { return bench_mixed_fill<str::string>(); }, s); }, {}}
#endif
    };
    compare("[1T] mixed_fill (1 GB)", c, 5);
  }

  // 10. Итоговая статистика pmalloc
  auto st = pmalloc::pm_stats();
  std::printf("=== pmalloc::pm_stats() ===\n");
  std::printf("  os_bytes        : %.2f MB\n", st.os_bytes / (1024.0 * 1024.0));
  std::printf("  os_peak_bytes   : %.2f MB\n", st.os_peak_bytes / (1024.0 * 1024.0));
  std::printf("  large_cache     : %.2f MB\n", st.large_cache_bytes / (1024.0 * 1024.0));
  std::printf("  os_maps/unmaps  : %llu / %llu\n",
              static_cast<unsigned long long>(st.os_maps),
              static_cast<unsigned long long>(st.os_unmaps));
  std::printf("  large allocs    : %llu (cache hits: %llu, %.1f%%)\n",
              static_cast<unsigned long long>(st.large_allocs),
              static_cast<unsigned long long>(st.large_cache_hits),
              st.large_allocs ? (100.0 * st.large_cache_hits / st.large_allocs) : 0.0);
  return 0;
}