// ptype_test.cpp
//
// Linux (GCC):        g++ -O2 -std=c++20 -mavx2 -pthread ptype_test.cpp -o
// ptype_test Windows (clang-cl): clang-cl /O2 /std:c++20 /arch:AVX2
// ptype_test.cpp /Feptype_test.exe Windows (MSVC):     cl /O2 /std:c++20 /EHsc
// ptype_test.cpp /Feptype_test.exe
//
// Запуск:
//   ./ptype_test            — функциональные тесты + бенчмарки (Mops/s)
//   ./ptype_test oob_arr    — тест OOB для arr_t (должен упасть с abort)
//   ./ptype_test oob_vec    — тест OOB для vec_t (должен упасть с abort)
//   ./ptype_test oob_neg    — тест OOB с отрицательным индексом (-1 ->
//   SIZE_MAX)

#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "pmalloc_win.hpp"
#else
#include "pmalloc_posix.hpp"
#endif
// Если arr_t / vec_t вынесены в отдельный заголовок — подключи его здесь:
// #include "pmalloc_ptype.hpp"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define PT_NOINLINE __declspec(noinline)
#define PT_BARRIER() _ReadWriteBarrier()
#else
#define PT_NOINLINE __attribute__((noinline))
#define PT_BARRIER() __asm__ volatile("" ::: "memory")
#endif

using clk = std::chrono::steady_clock;
static volatile uint64_t g_sink = 0;

static double secs(clk::time_point a) {
  return std::chrono::duration<double>(clk::now() - a).count();
}

static double mops(size_t ops, double t) { return double(ops) / t / 1e6; }

// ------------------------------------------------------------------ OOB
// краш-тесты
template <typename T>
using tp = pmalloc::type<T>;
static void test_oob_arr() {
  pmalloc::ptype::arr_t<int, 8> arr = {1, 2, 3, 4, 5, 6, 7, 8};
  std::printf("[OOB] arr_t<int, 8>: accessing index 8 (must abort)...\n");
  std::fflush(stdout);
  int v = arr[8];
  std::printf("[FAIL] unreachable: %d\n", v);
}

static void test_oob_vec() {
  pmalloc::ptype::vec_t<int> vec = {10, 20, 30};
  std::printf(
      "[OOB] vec_t<int> (size=%zu): accessing index 3 (must abort)...\n",
      vec.size());
  std::fflush(stdout);
  int v = vec[3];
  std::printf("[FAIL] unreachable: %d\n", v);
}

static void test_oob_neg() {
  pmalloc::ptype::vec_t<int> vec = {1, 2, 3, 4};
  size_t bad_idx = static_cast<size_t>(-1);
  std::printf("[OOB] vec_t<int>: accessing index -1 (%zu) (must abort)...\n",
              bad_idx);
  std::fflush(stdout);
  int v = vec[bad_idx];
  std::printf("[FAIL] unreachable: %d\n", v);
}
static void test_uaf_vec() {
  pmalloc::vec<pmalloc::type<int>> v;
  v.push(tp<int>{1});
  auto r = v.reference(0); // takes gen
  v.reserve(100);          // m_gen++ and memory reallocates
  r.get();                 // CRASH: UAF detected
}
static void test_overflow() {
    pmalloc::type<int32_t> val{INT32_MAX};
    PT_BARRIER();
    val += tp<int>{100}; // или val = val + 100;
}
struct data{
 int f = 0;
};
static void test_uaf_pptr(){
   pmalloc::pptr::handle<data> f = pmalloc::pptr::ptr<data>();
    pmalloc::pptr::del(f);
    std::printf("%d",f->f);
}
static void test_df_pptr() {
    pmalloc::pptr::handle<data> f = pmalloc::pptr::ptr<data>();
    pmalloc::pptr::del(f);
    pmalloc::pptr::del(f);
}
// ------------------------------------------------------------------
// функциональные тесты

static void test_correctness() {
  // 1. arr_t + std::span
  {
    pmalloc::ptype::arr_t<int, 8> arr = {1, 2, 3, 4, 5, 6, 7, 8};
    assert(arr.size() == 8);
    std::span<int> sp{arr};
    int sum = 0;
    for (int x : sp)
      sum += x;
    assert(sum == 36);
    arr[0] = 100;
    assert(arr[0] == 100);
  }

  // 2. vec_t: initializer_list + SBO (<= 32 элементов, без хипа)
  {
    pmalloc::ptype::vec_t<int> v = {1, 2, 3, 4, 5, 6, 7, 8};
    assert(v.size() == 8);
    assert(v.capacity() >= 32);
    std::span<int> sp{v};
    assert(sp.size() == 8 && sp[7] == 8);

    for (int i = 9; i <= 32; ++i)
      v.push(i);
    assert(v.size() == 32);
    assert(v[0] == 1 && v[31] == 32);

    // Переход из SBO в хип
    v.push(33);
    assert(v.size() == 33);
    assert(v.capacity() >= 64);
    assert(v[0] == 1 && v[31] == 32 && v[32] == 33);

    // Копирование (хип -> новый vec_t)
    pmalloc::ptype::vec_t<int> copy_v = v;
    assert(copy_v.size() == 33 && copy_v[32] == 33);

    // Копирование маленького поверх большого (хип -> SBO)
    pmalloc::ptype::vec_t<int> small_v = {7, 8, 9};
    copy_v = small_v;
    assert(copy_v.size() == 3 && copy_v[2] == 9);

    // Перемещение
    pmalloc::ptype::vec_t<int> moved_v = std::move(v);
    assert(moved_v.size() == 33 && moved_v[32] == 33);
    assert(v.size() == 0);
  }

  std::printf("correctness tests: OK\n\n");
}

// ------------------------------------------------------------------ бенчмарки
// (Mops/s)

template <typename Arr>
PT_NOINLINE static double bench_indexed_access(Arr &a, size_t rounds,
                                               size_t &ops) {
  const size_t n = a.size();
  ops = n * rounds;
  uint64_t sum = 0;
  auto t0 = clk::now();
  for (size_t r = 0; r < rounds; ++r) {
    PT_BARRIER();
    for (size_t i = 0; i < n; ++i) {
      sum += static_cast<uint64_t>(a[i]);
    }
  }
  double dt = secs(t0);
  g_sink = sum;
  return dt;
}

PT_NOINLINE static double bench_vec_push_sbo(size_t iters, size_t &ops) {
  constexpr size_t kSmall = 24; // влезает в SBO (32)
  ops = iters * kSmall;
  uint64_t sum = 0;
  auto t0 = clk::now();
  for (size_t it = 0; it < iters; ++it) {
    pmalloc::ptype::vec_t<int> v;
    for (int i = 0; i < int(kSmall); ++i)
      v.push(i);
    sum += v[kSmall - 1];
  }
  double dt = secs(t0);
  g_sink = sum;
  return dt;
}
PT_NOINLINE static double bench_to(){


}
PT_NOINLINE static double bench_stdvec_push_small(size_t iters, size_t &ops) {
  constexpr size_t kSmall = 24;
  ops = iters * kSmall;
  uint64_t sum = 0;
  auto t0 = clk::now();
  for (size_t it = 0; it < iters; ++it) {
    std::vector<int, pmalloc::pmallocator_cpp<int>> v;
    for (int i = 0; i < int(kSmall); ++i)
      v.push_back(i);
    sum += v[kSmall - 1];
  }
  double dt = secs(t0);
  g_sink = sum;
  return dt;
}

PT_NOINLINE static double bench_vec_push_heap(size_t rounds, size_t count,
                                              size_t &ops) {
  ops = rounds * count;
  uint64_t sum = 0;
  auto t0 = clk::now();
  for (size_t r = 0; r < rounds; ++r) {
    pmalloc::ptype::vec_t<int> v;
    for (size_t i = 0; i < count; ++i)
      v.push(static_cast<int>(i));
    sum += v[count - 1];
  }
  double dt = secs(t0);
  g_sink = sum;
  return dt;
}

PT_NOINLINE static double bench_stdvec_push_heap(size_t rounds, size_t count,
                                                 size_t &ops) {
  ops = rounds * count;
  uint64_t sum = 0;
  auto t0 = clk::now();
  for (size_t r = 0; r < rounds; ++r) {
    std::vector<int, pmalloc::pmallocator_cpp<int>> v;
    for (size_t i = 0; i < count; ++i)
      v.push_back(static_cast<int>(i));
    sum += v[count - 1];
  }
  double dt = secs(t0);
  g_sink = sum;
  return dt;
}

static void print_row(const char *name, double dt, size_t ops) {
  std::printf("  %-30s %8.2f ms  | %8.1f Mops/s  (%.2f ns/op)\n", name,
              dt * 1e3, mops(ops, dt), dt * 1e9 / double(ops));
}

static void run_benchmarks() {
  std::printf(
      "== arr_t vs std::array (indexed read, 1024 ints x 500k rounds) ==\n");
  {
    pmalloc::ptype::arr_t<int, 1024> pa{};
    std::array<int, 1024> sa{};
    for (size_t i = 0; i < 1024; ++i) {
      pa[i] = int(i);
      sa[i] = int(i);
    }

    size_t ops = 0;
    bench_indexed_access(pa, 1000, ops); // прогрев
    double t_pa = bench_indexed_access(pa, 500'000, ops);
    print_row("arr_t<int, 1024> [i]", t_pa, ops);

    bench_indexed_access(sa, 1000, ops);
    double t_sa = bench_indexed_access(sa, 500'000, ops);
    print_row("std::array<int, 1024> [i]", t_sa, ops);
  }

  std::printf(
      "\n== vec_t vs std::vector (indexed read, 4096 ints x 100k rounds) ==\n");
  {
    pmalloc::ptype::vec_t<int> pv;
    std::vector<int, pmalloc::pmallocator_cpp<int>> sv;
    pv.reserve(4096);
    sv.reserve(4096);
    for (int i = 0; i < 4096; ++i) {
      pv.push(i);
      sv.push_back(i);
    }

    size_t ops = 0;
    bench_indexed_access(pv, 1000, ops);
    double t_pv = bench_indexed_access(pv, 100'000, ops);
    print_row("vec_t<int> [i]", t_pv, ops);

    bench_indexed_access(sv, 1000, ops);
    double t_sv = bench_indexed_access(sv, 100'000, ops);
    print_row("std::vector<int,pmalloc::pmallocator_cpp<int>> [i]", t_sv, ops);
  }

  std::printf("\n== vec_t SBO vs std::vector (24 pushes x 1M vectors) ==\n");
  {
    size_t ops = 0;
    bench_vec_push_sbo(10'000, ops);
    double t_pv = bench_vec_push_sbo(1'000'000, ops);
    print_row("vec_t::push (SBO <= 32)", t_pv, ops);

    bench_stdvec_push_small(10'000, ops);
    double t_sv = bench_stdvec_push_small(1'000'000, ops);
    print_row("std::vector<pmalloc::pmallocator_cpp<int>>::push_back", t_sv,
              ops);
  }

  std::printf("\n== vec_t heap vs std::vector<pmalloc::pmallocator_cpp<int>> "
              "(100k pushes x 200 rounds) ==\n");
  {
    size_t ops = 0;
    bench_vec_push_heap(5, 100'000, ops);
    double t_pv = bench_vec_push_heap(200, 100'000, ops);
    print_row("vec_t::push (heap)", t_pv, ops);

    bench_stdvec_push_heap(5, 100'000, ops);
    double t_sv = bench_stdvec_push_heap(200, 100'000, ops);
    print_row("std::vector<pmalloc::pmallocator_cpp<int>>::push_back", t_sv,
              ops);
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    if (std::strcmp(argv[1], "oob_arr") == 0) {
      test_oob_arr();
      return 1;
    }
    if (std::strcmp(argv[1], "oob_vec") == 0) {
      test_oob_vec();
      return 1;
    }
    if (std::strcmp(argv[1], "oob_neg") == 0) {
      test_oob_neg();
      return 1;
    }
    if (std::strcmp(argv[1], "uaf_vec") == 0) {
      test_uaf_vec();
      return 1;
    }
    if (std::strcmp(argv[1], "i32_over") == 0) {
      test_overflow();
      return 1;
    }
    if(std::strcmp(argv[1], "uaf_pptr") == 0){
      test_uaf_pptr();
      return 1;
    }
    if(std::strcmp(argv[1], "df_pptr") == 0){
      test_df_pptr();
      return 1;
    }
    std::fprintf(stderr, "Usage: %s [oob_arr | oob_vec | oob_neg]\n", argv[0]);
    return 2;
  }

  test_correctness();
  run_benchmarks();
  return 0;
}
