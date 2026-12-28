// pmalloc benchmark v2: median of N runs, RSS/commit, pm_stats(), integrity checks.
//
//   Linux:   g++ -O2 -std=c++17 -DUSE_PM [-DPM_STATS] bench.cpp -o bench -pthread
//            g++ -O2 -std=c++17 bench.cpp -o bench_crt -pthread               (glibc)
//            g++ -O2 -std=c++17 -DUSE_MI bench.cpp -lmimalloc -o bench_mi -pthread
//   Windows: cl /O2 /std:c++17 /DUSE_PM bench.cpp psapi.lib
//
//   Запуск:  bench [reps=5] [threads=4] [full]
//            full — писать в блок целиком (memset), а не по байту на страницу.
//
// Что изменено относительно v1:
//   * блоки трогаются по байту на каждую страницу (форсирует page fault), опция `full` — целиком;
//   * кроме working set печатаются peak и commit (на Linux commit = VSZ);
//   * «верни память системе» вызывается у ВСЕХ аллокаторов (pm_collect / mi_collect / ReleaseFreeMemory / _heapmin|malloc_trim);
//   * целостность проверяется целиком (весь блок, а не 2 байта) и в многопоточном режиме тоже;
//   * новые сценарии: log-uniform размеры, живой набор 1..8KB, realloc-рост,
//     cross-thread fan-in (N->1) и ping-pong (оба потока освобождают чужие блоки).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <malloc.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif

#if defined(USE_PM)
#if defined(_WIN32)
#include "pmalloc_win.hpp"
#else
#include "pmalloc_posix.hpp"
#endif
#define NAME "pmalloc"
NOINLINE static void *A(size_t n) { return pmalloc::pm_malloc(n); }
NOINLINE static void F(void *p) { pmalloc::pm_free(p); }
NOINLINE static void *R(void *p, size_t n) { return pmalloc::pm_realloc(p, n); }
static void give_back() { pmalloc::pm_collect(); }
#elif defined(USE_MI)
extern "C" void *mi_malloc(size_t);
extern "C" void *mi_realloc(void *, size_t);
extern "C" void mi_free(void *);
extern "C" void mi_collect(bool);
#define NAME "mimalloc"
NOINLINE static void *A(size_t n) { return mi_malloc(n); }
NOINLINE static void F(void *p) { mi_free(p); }
NOINLINE static void *R(void *p, size_t n) { return mi_realloc(p, n); }
static void give_back() { mi_collect(true); }
#elif defined(USE_TC)
#include <gperftools/tcmalloc.h>
#include <gperftools/malloc_extension.h>
#define NAME "tcmalloc (gperftools)"
NOINLINE static void *A(size_t n) { return tc_malloc(n); }
NOINLINE static void F(void *p) { tc_free(p); }
NOINLINE static void *R(void *p, size_t n) { return tc_realloc(p, n); }
static void give_back() { MallocExtension::instance()->ReleaseFreeMemory(); }
#else
#define NAME "crt malloc"
NOINLINE static void *A(size_t n) { return std::malloc(n); }
NOINLINE static void F(void *p) { std::free(p); }
NOINLINE static void *R(void *p, size_t n) { return std::realloc(p, n); }
static void give_back() {
#if defined(_WIN32)
  _heapmin();
#else
  malloc_trim(0);
#endif
}
#endif

using clk = std::chrono::steady_clock;
static double secs(clk::time_point a) {
  return std::chrono::duration<double>(clk::now() - a).count();
}

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return (uint32_t)(s >> 11);
  }
};

// ---------------------------------------------------------------- память процесса
struct Mem {
  size_t rss = 0;    // working set (Windows) / RSS (Linux)
  size_t peak = 0;   // пик working set с начала процесса
  size_t commit = 0; // PrivateUsage (Windows) / VSZ (Linux)
};

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
static Mem mem_now() {
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc));
  Mem m;
  m.rss = pmc.WorkingSetSize;
  m.peak = pmc.PeakWorkingSetSize;
  m.commit = pmc.PrivateUsage;
  return m;
}
#else
#include <unistd.h>
static Mem mem_now() {
  Mem m;
  long ps = sysconf(_SC_PAGESIZE);
  if (FILE *f = std::fopen("/proc/self/statm", "r")) {
    long vsz = 0, rss = 0;
    if (std::fscanf(f, "%ld %ld", &vsz, &rss) == 2) {
      m.rss = (size_t)rss * (size_t)ps;
      m.commit = (size_t)vsz * (size_t)ps;
    }
    std::fclose(f);
  }
  if (FILE *f = std::fopen("/proc/self/status", "r")) {
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
      if (std::strncmp(line, "VmHWM:", 6) == 0) {
        size_t kb = 0;
        std::sscanf(line + 6, "%zu", &kb);
        m.peak = kb * 1024;
      }
    }
    std::fclose(f);
  }
  return m;
}
#endif

static double mb(size_t b) { return double(b) / (1024.0 * 1024.0); }

struct Snap {
  Mem mem;
#if defined(USE_PM)
  pmalloc::Stats st{};
#endif
};

static Snap snap() {
  Snap s;
  s.mem = mem_now();
#if defined(USE_PM)
  s.st = pmalloc::pm_stats();
#endif
  return s;
}

static std::string extra(const Snap &before, const Snap &after) {
#if defined(USE_PM)
  char buf[256];
  const auto &a = after.st;
  const auto &b = before.st;
  unsigned long long maps = a.os_maps - b.os_maps;
  unsigned long long lall = a.large_allocs - b.large_allocs;
  unsigned long long lhit = a.large_cache_hits - b.large_cache_hits;
  std::snprintf(buf, sizeof buf,
                "os %.1fM (peak %.1fM)  maps +%llu  large cache %.1fM",
                mb(a.os_bytes), mb(a.os_peak_bytes), maps, mb(a.large_cache_bytes));
  std::string s = buf;
  if (lall) {
    std::snprintf(buf, sizeof buf, "  large hit %.0f%%", 100.0 * double(lhit) / double(lall));
    s += buf;
  }
  return s;
#else
  (void)before;
  (void)after;
  return "";
#endif
}

// ---------------------------------------------------------------- работа с блоками
static bool g_touch_full = false;

// По байту на страницу: страницы реально коммитятся/фолтятся, но без цены memset.
static inline void touch(void *p, size_t n) {
  if (g_touch_full) {
    std::memset(p, 1, n);
    return;
  }
  volatile unsigned char *c = (volatile unsigned char *)p;
  for (size_t k = 0; k < n; k += 4096) c[k] = 1;
  c[n - 1] = 1;
}

// Полный паттерн блока: тег в первых 4 байтах, остальное — производный байт.
static inline void fill_block(unsigned char *p, uint32_t s, uint32_t tag) {
  std::memcpy(p, &tag, 4);
  std::memset(p + 4, (int)(unsigned char)(tag * 131u + 7u), s - 4);
}
static inline bool verify_block(const unsigned char *p, uint32_t s, uint32_t tag) {
  uint32_t t;
  std::memcpy(&t, p, 4);
  if (t != tag) return false;
  const unsigned char f = (unsigned char)(tag * 131u + 7u);
  for (uint32_t i = 4; i < s; ++i)
    if (p[i] != f) return false;
  return true;
}

// Заголовок для межпоточных тестов (размер 16..512).
static inline void write_hdr(void *vp, uint32_t s, uint64_t tag) {
  auto *p = (unsigned char *)vp;
  std::memcpy(p, &tag, 8);
  std::memcpy(p + 8, &s, 4);
  p[s - 1] = (unsigned char)tag;
}
static inline bool check_hdr(void *vp, uint64_t tag) {
  auto *p = (unsigned char *)vp;
  uint64_t t;
  uint32_t s;
  std::memcpy(&t, p, 8);
  std::memcpy(&s, p + 8, 4);
  return t == tag && s >= 16 && s <= 512 && p[s - 1] == (unsigned char)tag;
}

static inline void spin_wait(unsigned &n) {
  if (++n > 64) {
    std::this_thread::yield();
    n = 0;
  }
}

// SPSC-кольцо (head — только потребитель, tail — только производитель).
struct Ring {
  static constexpr size_t N = 1u << 12;
  std::atomic<void *> slot[N];
  alignas(64) size_t head = 0;
  alignas(64) size_t tail = 0;
  Ring() {
    for (auto &s : slot) s.store(nullptr, std::memory_order_relaxed);
  }
  bool try_push(void *p) {
    auto &s = slot[tail & (N - 1)];
    if (s.load(std::memory_order_acquire)) return false;
    s.store(p, std::memory_order_release);
    ++tail;
    return true;
  }
  bool try_pop(void *&p) {
    auto &s = slot[head & (N - 1)];
    p = s.load(std::memory_order_acquire);
    if (!p) return false;
    s.store(nullptr, std::memory_order_release);
    ++head;
    return true;
  }
};

// ---------------------------------------------------------------- тесты
static double t_pairs(size_t n, size_t sz, size_t &ops) {
  ops = n * 2;
  auto t = clk::now();
  for (size_t i = 0; i < n; ++i) {
    void *p = A(sz);
    touch(p, sz);
    F(p);
  }
  return secs(t);
}

static double t_batch(size_t rounds, size_t count, size_t sz, size_t &ops) {
  ops = rounds * count * 2;
  std::vector<void *> v(count);
  auto t = clk::now();
  for (size_t r = 0; r < rounds; ++r) {
    for (size_t i = 0; i < count; ++i) {
      v[i] = A(sz);
      touch(v[i], sz);
    }
    for (size_t i = 0; i < count; ++i) F(v[i]);
  }
  return secs(t);
}

static inline uint32_t pick_size(Rng &r, uint32_t min_sz, uint32_t span, bool logu) {
  if (!logu) return min_sz + r.next() % span;
  const uint32_t e = 4 + r.next() % 12; // октавы 2^4 .. 2^15  ->  16..65535
  const uint32_t base = 1u << e;
  return base + r.next() % base;
}

static double mixed_core(size_t n, uint64_t seed, uint32_t tid, bool check, bool &ok,
                         uint32_t min_sz, uint32_t span, bool logu = false) {
  const size_t slots = 10000;
  std::vector<unsigned char *> p(slots, nullptr);
  std::vector<uint32_t> sz(slots, 0), gen(slots, 0), tag(slots, 0);
  Rng r{seed};
  auto t = clk::now();
  for (size_t i = 0; i < n; ++i) {
    size_t k = r.next() % slots;
    if (p[k]) {
      if (check && !verify_block(p[k], sz[k], tag[k])) ok = false;
      F(p[k]);
    }
    uint32_t s = pick_size(r, min_sz, span, logu);
    p[k] = (unsigned char *)A(s);
    sz[k] = s;
    if (check) {
      tag[k] = (tid << 28) | ((++gen[k] & 0x3FFFu) << 14) | (uint32_t)k;
      fill_block(p[k], s, tag[k]);
    } else {
      touch(p[k], s);
    }
  }
  double d = secs(t);
  for (size_t k = 0; k < slots; ++k) {
    if (!p[k]) continue;
    if (check && !verify_block(p[k], sz[k], tag[k])) ok = false;
    F(p[k]);
  }
  return d;
}

static double t_mixed(size_t n, uint32_t min_sz, uint32_t span, bool logu, size_t &ops) {
  ops = n * 2;
  bool ok = true;
  return mixed_core(n, 42, 0, false, ok, min_sz, span, logu);
}

static int g_threads = 4;

static double t_threads(size_t per_thread, size_t &ops) {
  ops = per_thread * 2 * (size_t)g_threads;
  std::vector<std::thread> th;
  auto t = clk::now();
  for (int i = 0; i < g_threads; ++i)
    th.emplace_back([=] {
      bool ok = true;
      mixed_core(per_thread, 1234 + i, (uint32_t)i, false, ok, 16, 2033);
    });
  for (auto &x : th) x.join();
  return secs(t);
}

// Много живых блоков 1..8KB сразу: alloc всех, free в случайном порядке (проверяет кэш крупных блоков и память под нагрузкой).
static void live_core(size_t count, uint32_t min_sz, uint32_t span, int rounds, uint64_t seed) {
  std::vector<void *> v(count);
  Rng r{seed};
  for (int rd = 0; rd < rounds; ++rd) {
    for (size_t i = 0; i < count; ++i) {
      uint32_t s = min_sz + r.next() % span;
      v[i] = A(s);
      touch(v[i], s);
    }
    for (size_t i = count; i > 1; --i) std::swap(v[i - 1], v[r.next() % i]);
    for (size_t i = 0; i < count; ++i) F(v[i]);
  }
}

static double t_liveset(size_t count, int rounds, size_t &ops) {
  ops = count * (size_t)rounds * 2;
  auto t = clk::now();
  live_core(count, 1024, 7169, rounds, 31337);
  return secs(t);
}

static double t_liveset_mt(size_t total, int rounds, size_t &ops) {
  const size_t per = std::max<size_t>(1, total / (size_t)g_threads);
  ops = per * (size_t)g_threads * (size_t)rounds * 2;
  std::vector<std::thread> th;
  auto t = clk::now();
  for (int i = 0; i < g_threads; ++i)
    th.emplace_back([=] { live_core(per, 1024, 7169, rounds, 555 + (uint64_t)i * 17); });
  for (auto &x : th) x.join();
  return secs(t);
}

// Рост буфера как у vector: 16B -> 64KB шагами x1.5, потом free.
static double t_realloc(size_t n, bool &ok, size_t &ops) {
  size_t calls = 0;
  auto t = clk::now();
  for (size_t i = 0; i < n; ++i) {
    size_t sz = 16;
    auto *p = (unsigned char *)A(sz);
    p[0] = 1;
    ++calls;
    while (sz < 65536) {
      sz += sz / 2;
      p = (unsigned char *)R(p, sz);
      if (p[0] != 1) ok = false;
      p[sz - 1] = 1;
      ++calls;
    }
    F(p);
    ++calls;
  }
  ops = calls;
  return secs(t);
}

// 1 производитель -> 1 потребитель (SPSC).
static double t_cross(size_t n, bool &ok, size_t &ops) {
  ops = n * 2;
  Ring ring;
  auto t = clk::now();
  std::thread prod([&] {
    for (size_t i = 0; i < n; ++i) {
      void *p = A(64);
      *(uint64_t *)p = i;
      for (unsigned w = 0; !ring.try_push(p);) spin_wait(w);
    }
  });
  std::thread cons([&] {
    for (size_t i = 0; i < n; ++i) {
      void *p;
      for (unsigned w = 0; !ring.try_pop(p);) spin_wait(w);
      if (*(uint64_t *)p != i) ok = false;
      F(p);
    }
  });
  prod.join();
  cons.join();
  return secs(t);
}

// N производителей -> 1 потребитель: один поток освобождает блоки из сегментов многих владельцев.
static double t_fanin(size_t total, bool &ok, size_t &ops) {
  const int P = std::max(1, g_threads - 1);
  const size_t per = total / (size_t)P;
  ops = per * (size_t)P * 2;
  std::unique_ptr<Ring[]> rings(new Ring[P]);
  std::atomic<bool> good{true};
  auto t = clk::now();
  std::vector<std::thread> prod;
  for (int k = 0; k < P; ++k)
    prod.emplace_back([&, k] {
      Rng r{777 + (uint64_t)k * 13};
      for (size_t i = 0; i < per; ++i) {
        uint32_t s = 16 + r.next() % 497;
        void *p = A(s);
        write_hdr(p, s, ((uint64_t)k << 40) | i);
        for (unsigned w = 0; !rings[k].try_push(p);) spin_wait(w);
      }
    });
  std::thread cons([&] {
    std::vector<size_t> got((size_t)P, 0);
    size_t done = 0;
    const size_t all = per * (size_t)P;
    unsigned w = 0;
    while (done < all) {
      bool any = false;
      for (int k = 0; k < P; ++k) {
        void *p;
        while (got[(size_t)k] < per && rings[k].try_pop(p)) {
          if (!check_hdr(p, ((uint64_t)k << 40) | got[(size_t)k])) good = false;
          F(p);
          ++got[(size_t)k];
          ++done;
          any = true;
        }
      }
      if (any) w = 0;
      else spin_wait(w);
    }
  });
  for (auto &x : prod) x.join();
  cons.join();
  if (!good) ok = false;
  return secs(t);
}

// Два потока: каждый выделяет и отдаёт другому, и каждый освобождает чужие блоки.
static double t_pingpong(size_t n, bool &ok, size_t &ops) {
  ops = n * 4;
  Ring ab, ba;
  std::atomic<bool> good{true};
  auto worker = [&](Ring &out, Ring &in, uint64_t id, uint64_t other) {
    Rng r{9000 + id * 101};
    size_t popped = 0;
    auto drain = [&] {
      void *q;
      while (popped < n && in.try_pop(q)) {
        if (!check_hdr(q, (other << 40) | popped)) good = false;
        F(q);
        ++popped;
      }
    };
    for (size_t i = 0; i < n; ++i) {
      uint32_t s = 16 + r.next() % 497;
      void *p = A(s);
      write_hdr(p, s, (id << 40) | i);
      for (unsigned w = 0; !out.try_push(p);) {
        drain();
        spin_wait(w);
      }
      drain();
    }
    for (unsigned w = 0; popped < n;) {
      drain();
      spin_wait(w);
    }
  };
  auto t = clk::now();
  std::thread a([&] { worker(ab, ba, 1, 2); });
  std::thread b([&] { worker(ba, ab, 2, 1); });
  a.join();
  b.join();
  if (!good) ok = false;
  return secs(t);
}

static double t_large(size_t n, size_t sz, size_t &ops) {
  ops = n * 2;
  auto t = clk::now();
  for (size_t i = 0; i < n; ++i) {
    char *p = (char *)A(sz);
    touch(p, sz);
    F(p);
  }
  return secs(t);
}

// ---------------------------------------------------------------- запуск
static int g_reps = 5;

static void run(const char *name, const std::function<double(size_t &)> &fn) {
  size_t ops = 0;
  fn(ops); // прогрев, не учитывается
  Snap before = snap();
  std::vector<double> t;
  for (int i = 0; i < g_reps; ++i) t.push_back(fn(ops));
  std::sort(t.begin(), t.end());
  double med = t[t.size() / 2];
  Snap after = snap();
  std::printf("  %-26s %8.1f ms  (min %7.1f)  %7.1f Mops/s  rss %6.1fM peak %6.1fM commit %6.1fM  %s\n",
              name, med * 1e3, t.front() * 1e3, double(ops) / med / 1e6,
              mb(after.mem.rss), mb(after.mem.peak), mb(after.mem.commit),
              extra(before, after).c_str());
}

// Много аллокаций, потом 90% случайно освобождаем, затем просим ВСЕ аллокаторы вернуть память.
static void fragmentation() {
  const size_t n = 800000, sz = 256;
  std::vector<void *> v(n);
  Mem m0 = mem_now();
  for (size_t i = 0; i < n; ++i) {
    v[i] = A(sz);
    touch(v[i], sz);
  }
  Mem mfull = mem_now();
  Rng r{99};
  std::vector<void *> keep;
  for (size_t i = 0; i < n; ++i) {
    if (r.next() % 10 == 0) keep.push_back(v[i]);
    else F(v[i]);
  }
  Mem mfrag = mem_now();
  std::printf("  fragmentation (256B x800k, keep 10%%)\n");
  std::printf("    rss: start %.1fM  full %.1fM  after free 90%% %.1fM  (commit %.1fM)\n",
              mb(m0.rss), mb(mfull.rss), mb(mfrag.rss), mb(mfrag.commit));
#if defined(USE_PM)
  {
    auto t = pmalloc::pm_thread_stats();
    std::printf("    pm_thread_stats: %zu segments, live %.1fM / reserved %.1fM, utilization %.1f%%\n",
                t.segments, mb(t.live_bytes), mb(t.reserved_bytes), t.utilization * 100.0);
  }
#endif
  give_back();
  Mem mgb = mem_now();
  std::printf("    after give_back (%s): rss %.1fM  commit %.1fM\n",
#if defined(USE_PM)
              "pm_collect",
#elif defined(USE_MI)
              "mi_collect(true)",
#elif defined(USE_TC)
              "ReleaseFreeMemory",
#elif defined(_WIN32)
              "_heapmin",
#else
              "malloc_trim",
#endif
              mb(mgb.rss), mb(mgb.commit));
#if defined(USE_PM)
  {
    auto t2 = pmalloc::pm_thread_stats();
    auto s = pmalloc::pm_stats();
    std::printf("    pm: %zu segments, utilization %.1f%%, os %.1fM\n", t2.segments,
                t2.utilization * 100.0, mb(s.os_bytes));
  }
#endif
  for (void *p : keep) F(p);
}

#if defined(__clang__)
static const char *COMPILER_INFO = "clang-cl";
#elif defined(_MSC_VER)
static const char *COMPILER_INFO = "msvc-cl";
#elif defined(__GNUC__)
static const char *COMPILER_INFO = "gcc";
#else
static const char *COMPILER_INFO = "unknown-compiler";
#endif

int main(int argc, char **argv) {
  std::printf("%s\n", COMPILER_INFO);
  unsigned hw = std::thread::hardware_concurrency();
  g_threads = hw >= 4 ? 4 : (hw ? (int)hw : 1);
  if (argc > 1) g_reps = std::max(1, std::atoi(argv[1]));
  if (argc > 2) g_threads = std::max(1, std::atoi(argv[2]));
  if (argc > 3 && std::strcmp(argv[3], "full") == 0) g_touch_full = true;

  std::printf("%s   (median of %d runs after warm-up, %d threads for MT tests, touch=%s)\n", NAME,
              g_reps, g_threads, g_touch_full ? "full" : "page");
  Snap start = snap();
  std::printf("  start: rss %.1fM\n\n", mb(start.mem.rss));

  bool cross_ok = true, fan_ok = true, pp_ok = true, re_ok = true;

  run("pairs 32B x10M", [](size_t &o) { return t_pairs(10000000, 32, o); });
  run("pairs 1KB x5M", [](size_t &o) { return t_pairs(5000000, 1024, o); });
  run("batch 100k x64B x50", [](size_t &o) { return t_batch(50, 100000, 64, o); });
  run("mixed 16..2KB x5M", [](size_t &o) { return t_mixed(5000000, 16, 2033, false, o); });
  run("mixed 16B..32KB x1M", [](size_t &o) { return t_mixed(1000000, 16, 32768, false, o); });
  run("mixed log-uni 16..64K x2M", [](size_t &o) { return t_mixed(2000000, 16, 0, true, o); });
  run("threads mixed 3M ea", [](size_t &o) { return t_threads(3000000, o); });
  run("live set 32K x1..8KB x4", [](size_t &o) { return t_liveset(32768, 4, o); });
  run("live set MT 32K x1..8KB", [](size_t &o) { return t_liveset_mt(32768, 4, o); });
  run("realloc grow 16B->64KB", [&](size_t &o) { return t_realloc(60000, re_ok, o); });
  run("cross-thread free 2M", [&](size_t &o) { return t_cross(2000000, cross_ok, o); });
  run("cross-thread fan-in N->1", [&](size_t &o) { return t_fanin(2000000, fan_ok, o); });
  run("cross-thread ping-pong", [&](size_t &o) { return t_pingpong(1000000, pp_ok, o); });
  run("large 64KB x200k", [](size_t &o) { return t_large(200000, 64 * 1024, o); });
  run("large 1MB x20k", [](size_t &o) { return t_large(20000, 1 << 20, o); });

  bool ok_st = true, ok_mt = true;
  mixed_core(2000000, 7, 0, true, ok_st, 16, 2033);
  {
    std::atomic<bool> good{true};
    std::vector<std::thread> th;
    for (int i = 0; i < g_threads; ++i)
      th.emplace_back([&, i] {
        bool ok = true;
        mixed_core(1000000, 100 + (uint64_t)i, (uint32_t)i + 1, true, ok, 16, 2033);
        if (!ok) good = false;
      });
    for (auto &x : th) x.join();
    ok_mt = good;
  }
  std::printf("\n  integrity (full-block, 1 thread)    %s\n", ok_st ? "ok" : "CORRUPTION");
  std::printf("  integrity (full-block, %d threads)   %s\n", g_threads, ok_mt ? "ok" : "CORRUPTION");
  std::printf("  realloc keeps data                  %s\n", re_ok ? "ok" : "BAD");
  std::printf("  cross-thread payload (SPSC)         %s\n", cross_ok ? "ok" : "BAD");
  std::printf("  cross-thread payload (fan-in)       %s\n", fan_ok ? "ok" : "BAD");
  std::printf("  cross-thread payload (ping-pong)    %s\n\n", pp_ok ? "ok" : "BAD");

  fragmentation();

#if defined(USE_PM)
  pmalloc::Stats s = pmalloc::pm_stats();
  std::printf("\n  final pm_stats: os %.1fM (peak %.1fM)  maps %llu  unmaps %llu  large cache %.1fM (hot %.1fM)\n",
              mb(s.os_bytes), mb(s.os_peak_bytes), (unsigned long long)s.os_maps,
              (unsigned long long)s.os_unmaps, mb(s.large_cache_bytes), mb(s.large_cache_hot));
  std::printf("  large: %llu allocs, %llu served from cache\n", (unsigned long long)s.large_allocs,
              (unsigned long long)s.large_cache_hits);
#ifdef PM_STATS
  auto t = pmalloc::pm_thread_stats();
  std::printf("  main thread: %llu allocs, %llu frees, %llu remote frees   exited threads: %llu / %llu / %llu\n",
              (unsigned long long)t.allocs, (unsigned long long)t.frees,
              (unsigned long long)t.remote_frees, (unsigned long long)s.exited_allocs,
              (unsigned long long)s.exited_frees, (unsigned long long)s.exited_remote_frees);
#endif
#endif
  return (ok_st && ok_mt && re_ok && cross_ok && fan_ok && pp_ok) ? 0 : 1;
}