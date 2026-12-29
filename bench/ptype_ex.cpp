// ptype_tests.cpp — функциональные тесты + набор crash-тестов для safe-типов ptype
//
// Сборка (C++20):
//   MSVC:      cl /O2 /std:c++20 /EHsc ptype_tests.cpp /Feptype_tests.exe
//   clang-cl:  clang-cl /O2 /std:c++20 /EHsc ptype_tests.cpp /Feptype_tests.exe
//   GCC/Clang: g++ -O2 -std=c++20 -pthread ptype_tests.cpp -o ptype_tests
//
// Запуск:
//   ptype_tests              — всё: функциональные тесты + все crash-тесты (подпроцессами)
//   ptype_tests --func       — только функциональные тесты
//   ptype_tests --crash      — только crash-тесты
//   ptype_tests list         — список crash-режимов
//   ptype_tests <режим>      — один crash-режим (должен аварийно завершиться)
//
// Crash-тесты двух видов:
//   REQ   — обязаны быть пойманы проверкой (abort/fastfail + диагностика).
//           Провал даёт ненулевой код возврата ptype_tests.
//   PROBE — границы защиты, зависящие от дизайна (ref переживает пересозданный
//           vec, warn двойного pptr::del, wrap беззнаковых и т.п.). Результат
//           информационный: "caught" / "warn" / "abort" (без диагностики) /
//           "GAP", код возврата не меняют. Все тесты используют только safe API.
//
// Допущения об API (всё взято из вашего ptype.cpp / pmalloc_bench.cpp):
//   ptype::vec_t<int>: push, size, capacity, reserve, operator[], init-list,
//                      копирование/перемещение, std::span
//   ptype::arr_t<T,N>: init-list, operator[], size
//   pmalloc::vec<pmalloc::type<int>>: push, reserve, reference(i).get()
//   pmalloc::type<T>: строгий safe-тип. Ввод только через type<T>{x} (explicit, точный T),
//                      операторы принимают type<T>, operator T() явный, смешивание с сырыми
//                      числами запрещено на этапе компиляции (см. блок static_assert ниже)
//   Все crash-тесты используют только safe API: сырой pm_malloc/pm_free и голые
//   ссылки из operator[] не используются.

#include <climits>
#include <limits>
#include <optional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "pmalloc_win.hpp"
#else
#include "pmalloc_posix.hpp"
#include <sys/wait.h>
#endif

using pvec = pmalloc::ptype::vec_t<int>;
template <class T, size_t N> using parr = pmalloc::ptype::arr_t<T, N>;

using I32 = pmalloc::type<int32_t>;
using I64 = pmalloc::type<int64_t>;
using I8 = pmalloc::type<int8_t>;

struct PS { int v; };

// ============================================================ compile-time контракт
// Вне шаблона невалидное выражение в requires-expression это hard error, поэтому через концепты.
#define PT_CAN_BIN(NAME, OP)                                                                \
  template <class A, class B> concept NAME = requires(A a, B b) { a OP b; };
PT_CAN_BIN(can_add, +) PT_CAN_BIN(can_sub, -) PT_CAN_BIN(can_mul, *) PT_CAN_BIN(can_div, /)
PT_CAN_BIN(can_mod, %) PT_CAN_BIN(can_addeq, +=) PT_CAN_BIN(can_subeq, -=) PT_CAN_BIN(can_muleq, *=)
PT_CAN_BIN(can_diveq, /=) PT_CAN_BIN(can_modeq, %=) PT_CAN_BIN(can_eq, ==) PT_CAN_BIN(can_lt, <)
PT_CAN_BIN(can_assign, =)
#undef PT_CAN_BIN

// safe + safe: есть, и тип результата проверяемый
static_assert(can_add<I32, I32> && can_sub<I32, I32> && can_mul<I32, I32> && can_div<I32, I32> &&
              can_mod<I32, I32> && can_addeq<I32, I32> && can_subeq<I32, I32> &&
              can_muleq<I32, I32> && can_diveq<I32, I32> && can_modeq<I32, I32>);
static_assert(std::is_same_v<decltype(std::declval<I32>() + std::declval<I32>()), I32>);
static_assert(std::is_same_v<decltype(std::declval<I32>() / std::declval<I32>()), I32>);
static_assert(std::is_same_v<decltype(-std::declval<I32>()), I32>);
static_assert(can_eq<I32, I32> && can_lt<I32, I32>);
// сырой слева / справа: ошибка компиляции
static_assert(!can_add<int, I32> && !can_add<I32, int>);
static_assert(!can_sub<int, I32> && !can_sub<I32, int>);
static_assert(!can_mul<int, I32> && !can_mul<I32, int>);
static_assert(!can_div<int, I32> && !can_div<I32, int>);   // left_raw_div0
static_assert(!can_mod<int, I32> && !can_mod<I32, int>);
static_assert(!can_addeq<I32, int> && !can_subeq<I32, int> && !can_muleq<I32, int> &&
              !can_diveq<I32, int> && !can_modeq<I32, int>);
static_assert(!can_eq<I32, int> && !can_lt<I32, int>);
static_assert(!can_assign<I32, int> && !can_assign<I32, long long>);
// смешанные ширины
static_assert(!can_mul<I32, long long> && !can_add<I32, I64> && !can_add<I64, I32>);
static_assert(!can_assign<I32, I64>);
// конструирование: только explicit из точного T
static_assert(std::is_constructible_v<I32, int32_t>);
static_assert(!std::is_constructible_v<I32, long long> && !std::is_constructible_v<I32, int64_t>);
static_assert(!std::is_constructible_v<I32, I64> && !std::is_constructible_v<I32, unsigned>);
static_assert(std::is_constructible_v<I8, int8_t> && !std::is_constructible_v<I8, int>);
static_assert(!std::is_convertible_v<int32_t, I32>);         // нет неявного ввода
static_assert(!std::is_convertible_v<I32, int32_t>);         // нет неявного выхода
static_assert(std::is_trivially_copyable_v<I32>);

static volatile uint64_t g_sink = 0;

// Коды выхода дочернего процесса
static constexpr int kExitSurvived = 99; // crash-функция вернулась: проверка не сработала
static constexpr int kExitSkip = 77;     // нужного оператора нет в API

// ============================================================ утилиты

template <class X> static int64_t as_i64(const X &x) {
  if constexpr (std::is_arithmetic_v<X>)
    return static_cast<int64_t>(x);
  else if constexpr (requires { static_cast<int64_t>(x); })
    return static_cast<int64_t>(x);
  else if constexpr (requires { x.get(); })
    return as_i64(x.get());
  else if constexpr (requires { x.value(); })
    return as_i64(x.value());
  else
    static_assert(sizeof(X) == 0, "as_i64: не знаю, как прочитать значение (нужен .get()/.value()/operator T)");
}

static void fill(pvec &v, size_t n) {
  for (size_t i = 0; i < n; ++i)
    v.push(static_cast<int>(i * 3 + 1));
}

static bool content_ok(pvec &v, size_t n) {
  if (v.size() != n)
    return false;
  for (size_t i = 0; i < n; ++i)
    if (v[i] != static_cast<int>(i * 3 + 1))
      return false;
  return true;
}

static void use(int x) { g_sink = static_cast<uint64_t>(x); }

[[maybe_unused, noreturn]] static void skip_missing(const char *what) {
  std::fprintf(stderr, "SKIP: operator '%s' is not available for this type\n", what);
  std::exit(kExitSkip);
}

// ============================================================ функциональные тесты

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                   \
  do {                                                                             \
    ++g_checks;                                                                    \
    if (!(c)) {                                                                    \
      ++g_fail;                                                                    \
      std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #c);                 \
    }                                                                              \
  } while (0)

static void func_vec_sizes() {
  // Размеры вокруг границы SBO (32) и степеней двойки
  for (size_t n : {size_t(0), size_t(1), size_t(2), size_t(31), size_t(32), size_t(33), size_t(63),
                   size_t(64), size_t(65), size_t(1000), size_t(100000)}) {
    pvec v;
    fill(v, n);
    CHECK(v.size() == n);
    CHECK(v.capacity() >= n);
    CHECK(content_ok(v, n));
  }
}

static void func_vec_sbo_transition() {
  pvec v;
  fill(v, 32);
  CHECK(v.capacity() >= 32);
  CHECK(content_ok(v, 32));
  v.push(static_cast<int>(32 * 3 + 1)); // 33-й элемент: SBO -> heap
  CHECK(v.size() == 33);
  CHECK(v.capacity() >= 64);
  CHECK(content_ok(v, 33));
}

static void func_vec_copy_move() {
  // Копия независима (heap и SBO)
  for (size_t n : {size_t(5), size_t(40)}) {
    pvec a;
    fill(a, n);
    pvec b = a;
    {
      std::span<int> sb{b};
      sb[0] = -1;
    }
    CHECK(a[0] == 1);
    CHECK(b[0] == -1);
    CHECK(a.size() == n && b.size() == n);
  }

  // Самоприсваивание
  {
    pvec a;
    fill(a, 40);
    pvec &ra = a;
    a = ra;
    CHECK(content_ok(a, 40));
  }

  // Перемещение: moved-from пуст и пригоден для повторного использования
  for (size_t n : {size_t(10), size_t(50)}) {
    pvec s;
    fill(s, n);
    pvec m = std::move(s);
    CHECK(m.size() == n);
    CHECK(content_ok(m, n));
    CHECK(s.size() == 0);
    s.push(7);
    CHECK(s.size() == 1 && s[0] == 7);
  }

  // Move-assign
  {
    pvec t;
    fill(t, 3);
    pvec m;
    fill(m, 50);
    t = std::move(m);
    CHECK(content_ok(t, 50));
  }

  // Heap -> SBO копированием
  {
    pvec big;
    fill(big, 40);
    pvec small;
    fill(small, 3);
    big = small;
    CHECK(content_ok(big, 3));
  }
}

static void func_vec_reserve() {
  pvec r;
  r.reserve(0);
  CHECK(r.size() == 0);
  r.reserve(1000);
  CHECK(r.capacity() >= 1000);
  fill(r, 10);
  CHECK(r.capacity() >= 1000);
  r.reserve(5); // уменьшать нельзя
  CHECK(content_ok(r, 10));
}

static void func_arr() {
  parr<int, 8> a = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(a.size() == 8);
  CHECK(a[0] == 1 && a[7] == 8);
  auto b = a;
  b[0] = 99;
  CHECK(a[0] == 1 && b[0] == 99);
  std::span<int> sp{a};
  int sum = 0;
  for (int x : sp)
    sum += x;
  CHECK(sum == 36);
}

// Корректная арифметика у самых границ — НЕ должна падать.
// Все операторы обязаны существовать (static_assert выше), без if constexpr-пропусков.
template <class T> static void func_arith_valid() {
  using V = pmalloc::type<T>;
  constexpr T mx = std::numeric_limits<T>::max();
  constexpr T mn = std::numeric_limits<T>::min();
  auto k = [](int n) { return V{static_cast<T>(n)}; };
  {
    V a{static_cast<T>(mx - 1)}, b = k(1);
    CHECK(as_i64(a + b) == static_cast<int64_t>(mx));
  }
  {
    V a{static_cast<T>(mn + 1)}, b = k(1);
    CHECK(as_i64(a - b) == static_cast<int64_t>(mn));
  }
  {
    V a = k(1), b{mx};
    CHECK(as_i64(a * b) == static_cast<int64_t>(mx));
  }
  {
    V a{mx};
    CHECK(as_i64(-a) == -static_cast<int64_t>(mx));
  }
  {
    V a{static_cast<T>(mx - 1)};
    ++a;
    CHECK(as_i64(a) == static_cast<int64_t>(mx));
    V b{static_cast<T>(mn + 1)};
    --b;
    CHECK(as_i64(b) == static_cast<int64_t>(mn));
    V c = k(5);
    V old = c++;
    CHECK(as_i64(old) == 5 && as_i64(c) == 6);
    old = c--;
    CHECK(as_i64(old) == 6 && as_i64(c) == 5);
  }
  CHECK(as_i64(k(10) / k(3)) == 3);
  CHECK(as_i64(k(10) % k(3)) == 1);
  {
    V a = k(10);
    a += k(5);  // 15
    a -= k(3);  // 12
    a *= k(2);  // 24
    a /= k(4);  // 6
    a %= k(4);  // 2
    CHECK(as_i64(a) == 2);
  }
  CHECK(k(3) == k(3) && k(3) != k(4) && k(3) < k(4));
  CHECK(k(7).get() == static_cast<T>(7));
}

// Диагностика: возвращает ли операция type<T> (проверяемый тип) или падает
// обратно на голый T через неявное преобразование (тогда проверки нет вообще).
template <class T> static void audit_result_types(const char *tn) {
  using V = pmalloc::type<T>;
  auto report = [&](const char *op, bool exists, bool is_v) {
    if (!exists) std::printf("  [AUDIT] %-6s %-3s: no operator (compile error or fallback)\n", tn, op);
    else if (is_v) std::printf("  [AUDIT] %-6s %-3s: returns type<T>  (checked)\n", tn, op);
    else std::printf("  [AUDIT] %-6s %-3s: returns RAW T  (UNCHECKED fallback!)\n", tn, op);
  };
  using std::declval;
  using std::is_same_v;
  using std::remove_cvref_t;
#define PT_AUDIT_BIN(OP)                                                                   \
  if constexpr (requires { declval<V &>() OP declval<V &>(); })                            \
    report(#OP, true, is_same_v<remove_cvref_t<decltype(declval<V &>() OP declval<V &>())>, V>); \
  else report(#OP, false, false);
  PT_AUDIT_BIN(+) PT_AUDIT_BIN(-) PT_AUDIT_BIN(*) PT_AUDIT_BIN(/) PT_AUDIT_BIN(%)
#undef PT_AUDIT_BIN
  if constexpr (requires { -declval<V &>(); })
    report("neg", true, is_same_v<remove_cvref_t<decltype(-declval<V &>())>, V>);
  else report("neg", false, false);
  if constexpr (requires { ++declval<V &>(); })
    report("++", true, is_same_v<remove_cvref_t<decltype(++declval<V &>())>, V>);
  else report("++", false, false);
  if constexpr (requires { --declval<V &>(); })
    report("--", true, is_same_v<remove_cvref_t<decltype(--declval<V &>())>, V>);
  else report("--", false, false);
}

static void func_reference_valid() {
  pmalloc::vec<pmalloc::type<int>> v;
  v.push(pmalloc::type<int>{1});
  v.push(pmalloc::type<int>{2});
  auto r0 = v.reference(0);
  CHECK(as_i64(r0.get()) == 1);
  v.reserve(100);                 // r0 теперь устарела, берём новую
  auto r1 = v.reference(1);
  CHECK(as_i64(r1.get()) == 2);
}

struct ThrowingCtor {
  ThrowingCtor() { throw 42; }
};

static void func_pptr_basics() {
  auto h = pmalloc::pptr::ptr<PS>(PS{7});
  CHECK(h.valid() && h->v == 7);
  {
    pmalloc::pptr::pin_guard<PS> g(h);
    CHECK(bool(g) && g->v == 7);
  }
  CHECK(pmalloc::pptr::del(h));
  CHECK(!h.valid());
  CHECK(h.get() == nullptr);
  {
    pmalloc::pptr::pin_guard<PS> g(h); // на удалённом handle — пустой guard
    CHECK(!bool(g));
  }
  // Двойной del через safe API: предупреждение (отключаем шум) + false
  auto h2 = pmalloc::pptr::ptr<PS>(PS{8});
  CHECK(pmalloc::pptr::del(h2));
  bool warn_was = pmalloc::pptr::warn_double_free.exchange(false);
  CHECK(!pmalloc::pptr::del(h2));
  pmalloc::pptr::warn_double_free.store(warn_was);
  CHECK(!h2.valid());
}

static void func_pptr_ctor_throw() {
  int caught = 0;
  for (int i = 0; i < 5000; ++i) {
    try {
      auto h = pmalloc::pptr::ptr<ThrowingCtor>();
      (void)h;
    } catch (int v) {
      if (v == 42)
        ++caught;
    }
  }
  // 5000 > max_ptrs (4096): исключение конструктора не должно течь слотами
  CHECK(caught == 5000);
  auto h = pmalloc::pptr::ptr<PS>(PS{9});
  CHECK(h.valid() && h->v == 9);
  CHECK(pmalloc::pptr::del(h, 1));
  CHECK(!h.valid());
}

static bool run_functional() {
  std::printf("== functional tests ==\n");
  func_vec_sizes();
  func_vec_sbo_transition();
  func_vec_copy_move();
  func_vec_reserve();
  func_arr();
  func_arith_valid<int32_t>();
  func_arith_valid<int64_t>();
  func_reference_valid();
  func_pptr_basics();
  func_pptr_ctor_throw();
  audit_result_types<int32_t>("int32");
  audit_result_types<int64_t>("int64");
  std::printf("  %d checks, %d failed\n\n", g_checks, g_fail);
  return g_fail == 0;
}

// ============================================================ crash-тесты
// Индексы/значения — через volatile, чтобы компилятор не свернул проверку.

// ---- OOB
static void c_oob_arr() { // как у вас: arr_t<int,8>[8]
  parr<int, 8> a = {1, 2, 3, 4, 5, 6, 7, 8};
  volatile size_t i = 8;
  use(a[i]);
}
static void c_oob_vec() { // size=3 внутри SBO (capacity 32)
  pvec v = {10, 20, 30};
  volatile size_t i = 3;
  use(v[i]);
}
static void c_oob_neg() { // -1 -> SIZE_MAX
  pvec v = {1, 2, 3, 4};
  volatile size_t i = static_cast<size_t>(-1);
  use(v[i]);
}
static void c_oob_arr_neg() {
  parr<int, 8> a = {1, 2, 3, 4, 5, 6, 7, 8};
  volatile size_t i = static_cast<size_t>(-1);
  use(a[i]);
}
static void c_oob_int_neg() { // типичный баг: int -1 неявно в size_t
  pvec v = {1, 2, 3, 4};
  volatile int k = -1;
  use(v[k]);
}
static void c_oob_huge() {
  pvec v = {1, 2, 3, 4};
  volatile size_t i = size_t(1) << 63;
  use(v[i]);
}
static void c_oob_sbo_edge() { // size=32 == граница SBO, индекс 32
  pvec v;
  fill(v, 32);
  volatile size_t i = 32;
  use(v[i]);
}
static void c_oob_heap() {
  pvec v;
  fill(v, 40);
  volatile size_t i = 40;
  use(v[i]);
}
static void c_oob_after_grow() { // size=33, capacity>=64: индекс 33 внутри capacity, но за size
  pvec v;
  fill(v, 33);
  volatile size_t i = 33;
  use(v[i]);
}
static void c_oob_empty() {
  pvec v;
  volatile size_t i = 0;
  use(v[i]);
}
static void c_oob_moved_from() {
  pvec v;
  fill(v, 5);
  pvec m = std::move(v);
  volatile size_t i = 0;
  use(v[i]); // v после move пуст
  use(m[0]);
}
static void c_oob_shrunk_assign() { // старые данные остались в буфере, но size уменьшился
  pvec big;
  fill(big, 40);
  pvec small;
  fill(small, 3);
  big = small;
  volatile size_t i = 3;
  use(big[i]);
}
static void c_oob_write() {
  pvec v = {1, 2, 3};
  volatile size_t i = 3;
  v[i] = 5;
  use(v[0]);
}
static void c_oob_vec_const() {
  const pvec v = {1, 2, 3};
  volatile size_t i = 3;
  use(v[i]);
}
static void c_oob_arr_const() {
  const parr<int, 8> a = {1, 2, 3, 4, 5, 6, 7, 8};
  volatile size_t i = 8;
  use(a[i]);
}
static void c_oob_front_empty() {
  pvec v;
  use(v.front());
}
static void c_oob_back_empty() {
  pvec v;
  use(v.back());
}
static void c_ref_oob() {
  pvec v = {1, 2, 3};
  volatile size_t i = 3;
  auto r = v.reference(i);
  use(r.get());
}

// ---- UAF
static void c_uaf_vec() { // как у вас: reserve -> реаллокация
  pmalloc::vec<pmalloc::type<int>> v;
  v.push(pmalloc::type<int>{1});
  auto r = v.reference(0);
  v.reserve(100);
  use(as_i64(r.get()));
}
static void c_uaf_push_grow() { // реаллокация через push
  pmalloc::vec<pmalloc::type<int>> v;
  v.push(pmalloc::type<int>{1});
  auto r = v.reference(0);
  for (int i = 0; i < 200; ++i)
    v.push(pmalloc::type<int>{i});
  use(as_i64(r.get()));
}
// PROBE: ref переживает уничтожение вектора (safe C++, без new/delete).
// std::optional не освобождает память, деструктор vec_t пишет m_gen = ~0.
static void c_uaf_optional_reset() {
  std::optional<pvec> o;
  o.emplace();
  o->push(1);
  auto r = o->reference(0);
  o.reset();
  use(r.get());
}
// REQ (regression): ref переживает вектор, а по тому же адресу создаётся новый
// vec. Раньше m_gen нового vec снова был 0 (ABA); теперь gen глобально уникален.
static void c_uaf_optional_recreate() {
  std::optional<pvec> o;
  o.emplace();
  o->push(1);
  auto r = o->reference(0);
  o.reset();
  o.emplace();
  o->push(99); // inline, без реаллокации -> m_gen остаётся 0
  int &x = r.get(); // gen 0 == 0, i 0 < len 1
  x = 123;
  use(r.get());
}
// Safe-версия голой ссылки: та же ситуация (рост вектора), но через reference().
static void c_uaf_ref_grow() {
  pvec v;
  fill(v, 4);
  auto r = v.reference(0);
  fill(v, 200); // реаллокация / выход из SBO -> m_gen++
  use(r.get());
}
// Safe double del: pptr::del дважды — warn + false, без abort.
static void c_pptr_double_del() {
  auto h = pmalloc::pptr::ptr<PS>(PS{5});
  bool first = pmalloc::pptr::del(h);
  bool second = pmalloc::pptr::del(h);
  use(first && !second);
}

// ---- Арифметика (pmalloc::type<T>). Только safe + safe, ввод через V{x}.
#define PT_BINOP_TEST(NAME, OP)                                                    \
  template <class T> static void NAME(T a0, T b0) {                                \
    using V = pmalloc::type<T>;                                                    \
    static_assert(requires(V a, V b) { a OP b; }, "operator " #OP " is missing");  \
    volatile T x = a0, y = b0;                                                     \
    V a{x}, b{y};                                                                  \
    auto c = a OP b;                                                               \
    static_assert(std::is_same_v<decltype(c), V>);                                 \
    g_sink = static_cast<uint64_t>(as_i64(c));                                     \
  }
PT_BINOP_TEST(t_add, +)
PT_BINOP_TEST(t_sub, -)
PT_BINOP_TEST(t_mul, *)
PT_BINOP_TEST(t_div, /)
PT_BINOP_TEST(t_mod, %)

#define PT_ASSIGN_TEST(NAME, OP)                                                   \
  template <class T> static void NAME(T a0, T b0) {                                \
    using V = pmalloc::type<T>;                                                    \
    static_assert(requires(V a, V b) { a OP b; }, "operator " #OP " is missing");  \
    volatile T x = a0, y = b0;                                                     \
    V a{x}, b{y};                                                                  \
    a OP b;                                                                        \
    g_sink = static_cast<uint64_t>(as_i64(a));                                     \
  }
PT_ASSIGN_TEST(t_add_assign, +=)
PT_ASSIGN_TEST(t_sub_assign, -=)
PT_ASSIGN_TEST(t_mul_assign, *=)
PT_ASSIGN_TEST(t_div_assign, /=)
PT_ASSIGN_TEST(t_mod_assign, %=)

template <class T> static void t_neg(T a0) {
  using V = pmalloc::type<T>;
  static_assert(requires(V a) { -a; }, "unary - is missing");
  volatile T x = a0;
  V a{x};
  auto c = -a;
  g_sink = static_cast<uint64_t>(as_i64(c));
}
template <class T> static void t_inc(T a0) {
  using V = pmalloc::type<T>;
  static_assert(requires(V a) { ++a; }, "++ is missing");
  volatile T x = a0;
  V a{x};
  ++a;
  g_sink = static_cast<uint64_t>(as_i64(a));
}
template <class T> static void t_dec(T a0) {
  using V = pmalloc::type<T>;
  static_assert(requires(V a) { --a; }, "-- is missing");
  volatile T x = a0;
  V a{x};
  --a;
  g_sink = static_cast<uint64_t>(as_i64(a));
}
template <class T> static void t_postinc(T a0) {
  using V = pmalloc::type<T>;
  static_assert(requires(V a) { a++; }, "post ++ is missing");
  volatile T x = a0;
  V a{x};
  V old = a++;
  g_sink = static_cast<uint64_t>(as_i64(old));
}
template <class T> static void t_postdec(T a0) {
  using V = pmalloc::type<T>;
  static_assert(requires(V a) { a--; }, "post -- is missing");
  volatile T x = a0;
  V a{x};
  V old = a--;
  g_sink = static_cast<uint64_t>(as_i64(old));
}


// ---- reserve / erase
static void c_reserve_huge() { // bytes = new_cap * sizeof(int) переполняет size_t
  pvec v;
  volatile size_t n = SIZE_MAX / sizeof(int) + 1;
  v.reserve(n);
  v.push(1);
  use(v[0]);
}
static void c_reserve_nomem() { 
  pvec v;
  volatile size_t n = SIZE_MAX / sizeof(int);
  v.reserve(n);
}
static void c_erase_oob() { pvec v = {1, 2, 3}; volatile size_t i = 2, c = 5; v.erase(i, c); }
static void c_erase_oob_count() { pvec v = {1, 2, 3}; volatile size_t c = SIZE_MAX; v.erase(1, c); }
static void c_erase_oob_index() { pvec v = {1, 2, 3}; volatile size_t i = SIZE_MAX; v.erase(i, 2); }

// ---- Инвалидация ref (gen)
static void c_uaf_erase() { pvec v = {1, 2, 3}; auto r = v.reference(0); v.erase(0, 1); use(r.get()); }
static void c_uaf_clear() { pvec v = {1, 2, 3}; auto r = v.reference(0); v.clear(); use(r.get()); }
static void c_uaf_reset() { pvec v = {1, 2, 3}; auto r = v.reference(0); v.reset(); use(r.get()); }
static void c_uaf_copy_assign() {
  pvec a = {1, 2, 3}, b = {4, 5};
  auto r = a.reference(0); a = b; use(r.get());
}
static void c_uaf_move_assign() { // ref на приёмник
  pvec a = {1, 2, 3}, b = {4, 5};
  auto r = a.reference(0); a = std::move(b); use(r.get());
}
static void c_uaf_moved_from() {  // ref на источник (other.m_gen++)
  pvec a = {1, 2, 3};
  auto r = a.reference(0); pvec b = std::move(a); use(r.get());
}
static void c_uaf_pop_back() {
  pvec v = {1, 2, 3};
  auto r = v.reference(2);
  v.pop_back();
  use(r.get());
}

// ---- pptr
static void c_pptr_uaf() { // handle-> после del
  auto h = pmalloc::pptr::ptr<PS>(PS{5});
  pmalloc::pptr::del(h);
  use(h->v);
}
static void c_pptr_stale_reuse() { // старый handle после переиспользования слота
  auto h1 = pmalloc::pptr::ptr<PS>(PS{1});
  pmalloc::pptr::del(h1);
  auto h2 = pmalloc::pptr::ptr<PS>(PS{2}); // слот, скорее всего, тот же
  use(h2->v);
  use(h1->v);                              // id другой -> должен быть UAF
}
static void c_pptr_copy_alias_del() { // как cuaf.cpp: копия handle удаляет, оригинал ещё жив
  auto h = pmalloc::pptr::ptr<PS>(PS{42});
  auto alias = h;
  pmalloc::pptr::del(alias, 1); // зануляется только копия alias
  use(h->v);                    // в слоте id=0 -> UAF
}
struct CrashTest {
  const char *name;
  void (*fn)();
  const char *keyword; // что должно быть в выводе; nullptr — не проверять
  bool required;
  const char *what;
};

static const CrashTest kTests[] = {
    // --- OOB (REQ)
    {"oob_arr", c_oob_arr, "OOB", true, "arr_t[8] on size 8"},
    {"oob_vec", c_oob_vec, "OOB", true, "vec_t[3] on size 3 (SBO)"},
    {"oob_neg", c_oob_neg, "OOB", true, "vec_t[-1 as size_t]"},
    {"oob_arr_neg", c_oob_arr_neg, "OOB", true, "arr_t[-1 as size_t]"},
    {"oob_int_neg", c_oob_int_neg, "OOB", true, "vec_t[int -1] implicit conversion"},
    {"oob_huge", c_oob_huge, "OOB", true, "vec_t[1<<63]"},
    {"oob_sbo_edge", c_oob_sbo_edge, "OOB", true, "size==32 (SBO limit), index 32"},
    {"oob_heap", c_oob_heap, "OOB", true, "heap vec, index == size"},
    {"oob_after_grow", c_oob_after_grow, "OOB", true, "size 33 < capacity, index 33"},
    {"oob_empty", c_oob_empty, "OOB", true, "empty vec[0]"},
    {"oob_moved_from", c_oob_moved_from, "OOB", true, "moved-from vec[0]"},
    {"oob_shrunk_assign", c_oob_shrunk_assign, "OOB", true, "stale data after copy-assign shrink"},
    {"oob_write", c_oob_write, "OOB", true, "write v[size]"},
    {"oob_vec_const", c_oob_vec_const, "OOB", true, "const vec_t[3] on size 3"},
    {"oob_arr_const", c_oob_arr_const, "OOB", true, "const arr_t[8] on size 8"},
    {"oob_front_empty", c_oob_front_empty, "OOB", true, "front() on empty vec"},
    {"oob_back_empty", c_oob_back_empty, "OOB", true, "back() on empty vec"},
    {"ref_oob", c_ref_oob, "OOB", true, "reference(3) on size 3"},
    // --- erase / reserve (REQ)
    {"erase_oob", c_erase_oob, "OOB", true, "erase(2,5) on size 3"},
    {"erase_oob_count", c_erase_oob_count, "OOB", true, "erase(1, SIZE_MAX)"},
    {"erase_oob_index", c_erase_oob_index, "OOB", true, "erase(SIZE_MAX, 2)"},
    {"reserve_mul_overflow", c_reserve_huge, "overflow", true, "reserve(SIZE_MAX/4+1): size_t mul overflow"},
    // --- UAF
    {"uaf_vec", c_uaf_vec, "UAF", true, "reference after reserve()"},
    {"uaf_push_grow", c_uaf_push_grow, "UAF", true, "reference after push() realloc"},
    {"uaf_erase", c_uaf_erase, "UAF", true, "reference after erase()"},
    {"uaf_clear", c_uaf_clear, "UAF", true, "reference after clear()"},
    {"uaf_reset", c_uaf_reset, "UAF", true, "reference after reset()"},
    {"uaf_copy_assign", c_uaf_copy_assign, "UAF", true, "reference after copy-assign"},
    {"uaf_move_assign", c_uaf_move_assign, "UAF", true, "reference on move-assign target"},
    {"uaf_moved_from", c_uaf_moved_from, "UAF", true, "reference on moved-from vec"},
    {"uaf_pop_back", c_uaf_pop_back, "UAF", true, "reference after pop_back()"},
    {"uaf_optional_recreate", c_uaf_optional_recreate, "UAF", true, "ref after vec recreated at same address (gen ABA)"},
    // --- pptr (REQ)
    {"pptr_uaf", c_pptr_uaf, "UAF", true, "pptr handle-> after del"},
    {"pptr_stale_reuse", c_pptr_stale_reuse, "UAF", true, "stale handle after slot reuse"},
    {"pptr_alias_del", c_pptr_copy_alias_del, "UAF", true, "del through handle copy, use original"},
    // --- Арифметика (REQ)
    {"i32_over", [] { t_add_assign<int32_t>(INT32_MAX, 100); }, "overflow", true, "INT32_MAX += 100"},
    {"add_over", [] { t_add<int32_t>(INT32_MAX, 1); }, "overflow", true, "INT32_MAX + 1"},
    {"sub_under", [] { t_sub<int32_t>(INT32_MIN, 1); }, "overflow", true, "INT32_MIN - 1"},
    {"mul_over", [] { t_mul<int32_t>(46341, 46341); }, "overflow", true, "46341 * 46341"},
    {"neg_min", [] { t_neg<int32_t>(INT32_MIN); }, "overflow", true, "-INT32_MIN"},
    {"inc_over", [] { t_inc<int32_t>(INT32_MAX); }, "overflow", true, "++INT32_MAX"},
    {"dec_under", [] { t_dec<int32_t>(INT32_MIN); }, "overflow", true, "--INT32_MIN"},
    {"i64_over", [] { t_add<int64_t>(INT64_MAX, 1); }, "overflow", true, "INT64_MAX + 1"},
    {"i64_mul_over", [] { t_mul<int64_t>(INT64_MAX, 2); }, "overflow", true, "INT64_MAX * 2"},
    {"i64_neg_min", [] { t_neg<int64_t>(INT64_MIN); }, "overflow", true, "-INT64_MIN"},
    {"i8_over", [] { t_add<int8_t>(127, 1); }, "overflow", true, "int8 127 + 1"},
    {"min_div_m1", [] { t_div<int32_t>(INT32_MIN, -1); }, "overflow", true, "INT32_MIN / -1"},
    {"mod_zero", [] { t_mod<int32_t>(1, 0); }, "overflow", true, "1 % 0"},
    {"mod_min_m1", [] { t_mod<int32_t>(INT32_MIN, -1); }, "overflow", true, "INT32_MIN % -1"},
    {"sub_assign_under", [] { t_sub_assign<int32_t>(INT32_MIN, 1); }, "overflow", true, "INT32_MIN -= 1"},
    {"mul_assign_over", [] { t_mul_assign<int32_t>(46341, 46341); }, "overflow", true, "46341 *= 46341"},
    {"div_assign_zero", [] { t_div_assign<int32_t>(1, 0); }, "overflow", true, "1 /= 0"},
    {"mod_assign_zero", [] { t_mod_assign<int32_t>(1, 0); }, "overflow", true, "1 %= 0"},
    {"post_inc_over", [] { t_postinc<int32_t>(INT32_MAX); }, "overflow", true, "INT32_MAX++"},
    {"post_dec_under", [] { t_postdec<int32_t>(INT32_MIN); }, "overflow", true, "INT32_MIN--"},
    // --- PROBE: зависит от дизайна защиты (только safe API)
    {"uaf_optional_reset", c_uaf_optional_reset, "UAF", false, "reference outlives vec (optional reset)"},
    {"uaf_ref_grow", c_uaf_ref_grow, "UAF", false, "safe reference after vec growth"},
    {"pptr_double_del", c_pptr_double_del, "Warn!", false, "pptr::del twice (warn, no abort)"},
    {"reserve_nomem", c_reserve_nomem, nullptr, false, "reserve(SIZE_MAX/4): allocation fails"},
    {"div_zero", [] { t_div<int32_t>(1, 0); }, "overflow", false, "1 / 0"},
    {"u32_wrap", [] { t_sub<uint32_t>(0u, 1u); }, "overflow", false, "uint32 0 - 1 (wrap is legal C++)"},
    {"u32_add_wrap", [] { t_add<uint32_t>(UINT32_MAX, 1u); }, "overflow", false, "uint32 MAX + 1"},
};

// ============================================================ раннер

enum class Outcome { Aborted, HwFault, Survived, Skipped, Unknown };

static std::string slurp(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static Outcome run_child(const char *exe, const char *mode, const std::string &out, std::string &how) {
#ifdef _WIN32
  // cmd /c снимает внешние кавычки — оборачиваем команду ещё раз
  std::string cmd = std::string("\"\"") + exe + "\" " + mode + " >\"" + out + "\" 2>&1\"";
  int rc = std::system(cmd.c_str());
  unsigned code = static_cast<unsigned>(rc);
  char buf[32];
  std::snprintf(buf, sizeof buf, "exit 0x%08X", code);
  how = buf;
  if (code == 0xC0000409u || code == 3u) return Outcome::Aborted; // fastfail / abort()
  if (code == 0xC0000005u || code == 0xC0000094u || code == 0xC0000095u ||
      code == 0xC00000FDu) return Outcome::HwFault;
  if (code == static_cast<unsigned>(kExitSkip)) return Outcome::Skipped;
  if (code == static_cast<unsigned>(kExitSurvived) || code == 0u) return Outcome::Survived;
  return Outcome::Unknown;
#else
  std::string cmd = std::string("'") + exe + "' " + mode + " >'" + out + "' 2>&1";
  int rc = std::system(cmd.c_str());
  int sig = 0, code = -1;
  if (WIFSIGNALED(rc)) sig = WTERMSIG(rc);
  else if (WIFEXITED(rc)) {
    code = WEXITSTATUS(rc);
    if (code > 128) sig = code - 128; // sh сообщает сигнал как 128+N
  }
  char buf[48];
  if (sig) std::snprintf(buf, sizeof buf, "signal %d", sig);
  else std::snprintf(buf, sizeof buf, "exit %d", code);
  how = buf;
  if (sig == SIGABRT || sig == SIGILL || sig == SIGTRAP) return Outcome::Aborted;
  if (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE) return Outcome::HwFault;
  if (!sig && code == kExitSkip) return Outcome::Skipped;
  if (!sig && (code == kExitSurvived || code == 0)) return Outcome::Survived;
  return Outcome::Unknown;
#endif
}

static bool run_crash_suite(const char *exe) {
  std::printf("== crash tests (each in a child process) ==\n");
  int req_fail = 0, req_ok = 0, probe_caught = 0, probe_warned = 0,
      probe_aborted = 0, probe_gap = 0, skipped = 0;

  for (const auto &t : kTests) {
    const std::string out = std::string("ptype_out_") + t.name + ".tmp";
    std::string how;
    Outcome o = run_child(exe, t.name, out, how);
    std::string text = slurp(out);
    std::remove(out.c_str());

    // Диагностика засчитывается только по тексту, а не по коду выхода:
    // 0xC0000409/3 бывает и у std::abort() без сообщения (OOM и т.п.).
    bool keyword_ok = t.keyword && text.find(t.keyword) != std::string::npos;
    const char *tag;
    std::string note;

    if (o == Outcome::Skipped) {
      tag = "SKIP";
      ++skipped;
      note = "operator not available";
    } else if (o == Outcome::Aborted && keyword_ok) {
      tag = t.required ? "PASS" : "caught";
      t.required ? ++req_ok : ++probe_caught;
    } else if (o == Outcome::Survived && !t.required && keyword_ok) {
      tag = "warn";
      ++probe_warned;
      note = "diagnostic without abort (warn only)";
    } else if (o == Outcome::Aborted) {
      if (t.required) {
        tag = "FAIL";
        ++req_fail;
        note = t.keyword ? std::string("aborted, but no '") + t.keyword + "' diagnostic"
                         : "aborted without diagnostic";
      } else {
        tag = "abort";
        ++probe_aborted;
        note = "aborted without diagnostic (not checker)";
      }
    } else {
      if (o == Outcome::HwFault) note = "hardware fault, NOT caught by the checker";
      else if (o == Outcome::Survived) note = "survived (no check fired)";
      else note = "unexpected exit";
      tag = t.required ? "FAIL" : "GAP ";
      t.required ? ++req_fail : ++probe_gap;
    }

    std::printf("  [%-6s] %-22s %-50s %s%s%s\n", tag, t.name, t.what, how.c_str(),
                note.empty() ? "" : "  <- ", note.c_str());
  }

  std::printf("\n  required: %d passed, %d failed | probes: %d caught, %d warned, "
              "%d abort-no-diag, %d gaps | skipped: %d\n\n",
              req_ok, req_fail, probe_caught, probe_warned, probe_aborted,
              probe_gap, skipped);
  return req_fail == 0;
}

static int run_one_mode(const char *mode) {
  for (const auto &t : kTests) {
    if (std::strcmp(t.name, mode) == 0) {
      std::setvbuf(stdout, nullptr, _IONBF, 0); // не терять вывод при fastfail
      std::printf("[%s] %s (must abort)...\n", t.name, t.what);
      t.fn();
      std::printf("[SURVIVED] %s: no check fired\n", t.name);
      return kExitSurvived;
    }
  }
  return -1;
}

int main(int argc, char **argv) {
  if (argc > 1) {
    if (!std::strcmp(argv[1], "--func"))
      return run_functional() ? 0 : 1;
    if (!std::strcmp(argv[1], "--crash"))
      return run_crash_suite(argv[0]) ? 0 : 1;
    if (!std::strcmp(argv[1], "list")) {
      for (const auto &t : kTests)
        std::printf("%-18s %s  %s\n", t.name, t.required ? "REQ  " : "PROBE", t.what);
      return 0;
    }
    int rc = run_one_mode(argv[1]);
    if (rc >= 0)
      return rc;
    std::fprintf(stderr, "Unknown mode '%s'. Use: --func | --crash | list | <mode>\n", argv[1]);
    return 2;
  }

  bool ok = run_functional();
  ok = run_crash_suite(argv[0]) && ok;
  std::printf(ok ? "ALL REQUIRED TESTS PASSED\n" : "SOME REQUIRED TESTS FAILED\n");
  return ok ? 0 : 1;
}
