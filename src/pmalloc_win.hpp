// pmalloc - PahomEngine memory Allocator
// created: 19:52 , 06.10.26
// v0.9: constinit TLS heap + FLS cleanup, owner = TEB, lean pm_free,
//       avail/full segment lists, segment arena + pool, lazy carving,
//       remote_free on its own cache line.

#pragma once
#include <limits>
#include <vector>
#pragma message("pmalloc v 0.9 (windows)")
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <immintrin.h>
#include <memory>
#include <new>
#include <thread>
#include <type_traits>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#ifdef PM_STATS
#define PM_STAT(x) x
#else
#define PM_STAT(x) ((void)0)
#endif
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#ifndef PM_NOINLINE
#if defined(_MSC_VER) && !defined(__clang__)
#define PM_NOINLINE __declspec(noinline)
#else
#define PM_NOINLINE __attribute__((noinline))
#endif
#endif

/// @brief Пространство имен кастомного аллокатора памяти pmalloc.
namespace pmalloc {
constexpr std::size_t kSegmentSize = 64 * 1024;
constexpr std::size_t kAlign       = 16;
constexpr std::size_t kSmallMax    = 2 * 1024;
constexpr std::size_t kNumClasses  = kSmallMax / kAlign; // 128
constexpr std::size_t kLargeClass  = kNumClasses;

constexpr uint32_t kSegmentMagic = 0x504D5332u;
constexpr uint32_t kLargeMagic   = 0x504D4332u;

constexpr std::size_t kLargeMinBucket     = 16 * 1024;
constexpr std::size_t kLargeBuckets       = 80;
constexpr std::size_t kLargePerBucket     = 8;
constexpr std::size_t kLargeCacheMax      = 64 * 1024 * 1024;
constexpr std::size_t kLargeHotBudget     = 16 * 1024 * 1024;
constexpr uint32_t kFlagFresh = 1u;
constexpr uint32_t kFlagHot   = 2u;
constexpr std::size_t kLargeBucketBudget  = 4 * 1024 * 1024;
constexpr std::size_t kLargePerBucketMax  = 512;

// --- сегменты / арена ---
constexpr std::uint16_t kSegInFull = 1;                 ///< сегмент лежит в списке full
constexpr std::size_t kCarveBytes = 4096;               ///< сколько нарезать из bump за раз
constexpr std::size_t kFullScan = 16;                   ///< сколько full-сегментов смотреть за refill
constexpr std::size_t kArenaSize = 32 * 1024 * 1024;    ///< размер одного резерва адресов
constexpr std::size_t kArenaCommitChunk = 1024 * 1024;  ///< шаг коммита арены
constexpr std::size_t kPoolMax = 128;                   ///< макс. пустых закоммиченных сегментов в пуле (8MB)
constexpr std::size_t kPoolKeepOnCollect = 8;           ///< сколько оставить в пуле после pm_collect

/// @brief Узел свободного блока памяти в связанном списке.
struct FreeNode {
  FreeNode *next; ///< Указатель на следующий свободный узел.
};

struct ThreadHeap;

/// @brief Сегмент памяти аллокатора. Первая cache line - данные владельца,
/// вторая - remote_free (пишут другие потоки).
struct Segment {
  std::uint32_t magic;       ///< Магическое число.
  std::uint16_t size_class;  ///< Класс размера блока.
  std::uint16_t flags;       ///< kSegInFull.
  std::uint32_t block_size;  ///< Размер блока (для large: индекс бакета).
  std::uint32_t reserved;    ///< small: ceil(2^32/bs); large: флаги Fresh/Hot.
  FreeNode *free_list;       ///< Локальный список свободных блоков.
  std::atomic<std::uintptr_t> owner; ///< TEB потока-владельца, 0 = брошен.
  std::uint32_t used;        ///< Количество занятых блоков.
  std::uint32_t bump;        ///< Смещение первого ещё не нарезанного блока.
  std::size_t total_bytes;   ///< Общий размер сегмента в байтах.
  Segment *next;
  Segment *prev;
  alignas(64) std::atomic<FreeNode *> remote_free; ///< Блоки, освобождённые другими потоками.
};
static_assert(sizeof(Segment) == 128, "Segment layout");

/// @brief Куча конкретного потока. Trivial + constinit: доступ без guard.
struct ThreadHeap {
  Segment *active[kNumClasses]{}; ///< Активный сегмент (всегда в avail).
  Segment *avail[kNumClasses]{};  ///< Сегменты, где ещё есть место.
  Segment *full[kNumClasses]{};   ///< Сегменты без свободных блоков.
  Segment *scan[kNumClasses]{};   ///< Курсор просмотра full.
  bool dead = false;              ///< Куча освобождена (поток завершается).
#ifdef PM_STATS
  std::uint64_t n_alloc = 0;
  std::uint64_t n_free = 0;
  std::uint64_t n_remote = 0;
#endif
};

/// @brief Выравнивает значение вверх до кратного параметра alignment.
constexpr std::size_t align_up(std::size_t v, std::size_t a) noexcept {
  return (v + a - 1) & ~(a - 1);
}

constexpr std::size_t kHeader = align_up(sizeof(Segment), kAlign);
static_assert(kHeader % 64 == 0, "kHeader must be 64-aligned");

inline std::atomic<Segment *> g_abandoned{nullptr};

/// @brief Идентификатор текущего потока = адрес TEB (одна инструкция gs:[30h]).
inline std::uintptr_t cur_tid() noexcept {
  return reinterpret_cast<std::uintptr_t>(::NtCurrentTeb());
}

inline constinit thread_local ThreadHeap t_heap{};
inline constinit thread_local bool t_reg = false;

/// @brief Возвращает ссылку на кучу текущего потока.
inline ThreadHeap &tls_heap() noexcept { return t_heap; }

/// @brief Возвращает системный размер страницы памяти.
inline std::size_t page_size() noexcept {
  static const std::size_t ps = [] {
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    return static_cast<std::size_t>(si.dwPageSize);
  }();
  return ps;
}

/// @brief Возвращает системную гранулярность выделения памяти.
inline std::size_t granularity() noexcept {
  static const std::size_t g = [] {
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    return static_cast<std::size_t>(si.dwAllocationGranularity);
  }();
  return g;
}

inline std::atomic<std::size_t> g_os_bytes{0};
inline std::atomic<std::size_t> g_os_peak{0};
inline std::atomic<std::uint64_t> g_os_maps{0};
inline std::atomic<std::uint64_t> g_os_unmaps{0};
inline std::atomic<std::uint64_t> g_large_allocs{0};
inline std::atomic<std::uint64_t> g_large_hits{0};
inline std::atomic<std::uint64_t> g_dead_alloc{0}, g_dead_free{0},
    g_dead_remote{0};

inline void os_account_add(std::size_t bytes) noexcept {
  std::size_t now =
      g_os_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
  std::size_t pk = g_os_peak.load(std::memory_order_relaxed);
  while (now > pk &&
         !g_os_peak.compare_exchange_weak(pk, now, std::memory_order_relaxed)) {
  }
}
inline void os_account_sub(std::size_t bytes) noexcept {
  g_os_bytes.fetch_sub(bytes, std::memory_order_relaxed);
}

/// @brief Освобождает память, выделенную через ОС (только large-блоки).
inline void os_free(void *p, std::size_t bytes) noexcept {
  ::VirtualFree(p, 0, MEM_RELEASE);
  os_account_sub(bytes);
  g_os_unmaps.fetch_add(1, std::memory_order_relaxed);
}

/// @brief Дает подсказку ОС о том, что страница памяти больше не нужна.
inline void os_advise_free(void *p, std::size_t bytes) noexcept {
  ::VirtualAlloc(p, bytes, MEM_RESET, PAGE_READWRITE);
}

/// @brief Выделяет выровненную сырую память через Windows API.
inline void *os_alloc_aligned_raw(std::size_t bytes,
                                  std::size_t align) noexcept {
  if (granularity() % align == 0 || align % granularity() == 0) {
    if (align <= granularity()) {
      return ::VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT,
                            PAGE_READWRITE);
    }
  }
  if (bytes > SIZE_MAX - align)
    return nullptr;
  for (int attempt = 0; attempt < 8; ++attempt) {
    void *probe =
        ::VirtualAlloc(nullptr, bytes + align, MEM_RESERVE, PAGE_NOACCESS);
    if (!probe)
      return nullptr;
    std::uintptr_t a = align_up(reinterpret_cast<std::uintptr_t>(probe), align);
    ::VirtualFree(probe, 0, MEM_RELEASE);
    void *p = ::VirtualAlloc(reinterpret_cast<void *>(a), bytes,
                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p)
      return p;
  }
  return nullptr;
}

/// @brief Выделяет выровненную память с обновлением глобальной статистики.
inline void *os_alloc_aligned(std::size_t bytes, std::size_t align) noexcept {
  void *p = os_alloc_aligned_raw(bytes, align);
  if (!p)
    return nullptr;
  os_account_add(bytes);
  g_os_maps.fetch_add(1, std::memory_order_relaxed);
  return p;
}

// ===========================================================================
// Арена сегментов 64KB + глобальный пул
//   arena  - большой MEM_RESERVE, коммит кусками по 1MB
//   pool   - пустые закоммиченные сегменты (быстрый повторный старт)
//   cold   - пустые сегменты, у которых декоммичено всё кроме первой страницы
// Сегменты арены никогда не отдаются через MEM_RELEASE.
// ===========================================================================
inline std::atomic<int> g_seg_lock{0};
inline Segment *g_pool = nullptr;
inline std::size_t g_pool_n = 0;
inline Segment *g_cold = nullptr;
inline char *g_arena_cur = nullptr;
inline char *g_arena_end = nullptr;
inline char *g_arena_commit = nullptr;

inline void seg_lock() noexcept {
  unsigned spins = 0;
  for (;;) {
    if (!g_seg_lock.exchange(1, std::memory_order_acquire))
      return;
    while (g_seg_lock.load(std::memory_order_relaxed)) {
      if (++spins < 1024)
        _mm_pause();
      else
        ::SwitchToThread();
    }
  }
}
inline void seg_unlock() noexcept {
  g_seg_lock.store(0, std::memory_order_release);
}

/// @brief Берёт новый сегмент из арены (вызывать под seg_lock).
inline void *arena_take() noexcept {
  if (g_arena_cur == g_arena_end) {
    void *base =
        ::VirtualAlloc(nullptr, kArenaSize, MEM_RESERVE, PAGE_READWRITE);
    if (!base)
      return nullptr;
    g_os_maps.fetch_add(1, std::memory_order_relaxed);
    g_arena_cur = g_arena_commit = static_cast<char *>(base);
    g_arena_end = g_arena_cur + kArenaSize;
  }
  if (g_arena_cur == g_arena_commit) {
    if (!::VirtualAlloc(g_arena_commit, kArenaCommitChunk, MEM_COMMIT,
                        PAGE_READWRITE))
      return nullptr;
    g_arena_commit += kArenaCommitChunk;
    os_account_add(kArenaCommitChunk);
    g_os_maps.fetch_add(1, std::memory_order_relaxed);
  }
  void *r = g_arena_cur;
  g_arena_cur += kSegmentSize;
  return r;
}

/// @brief Возвращает готовый закоммиченный сегмент 64KB (без инициализации).
inline void *seg_alloc() noexcept {
  void *r = nullptr;
  const std::size_t ps = page_size();
  seg_lock();
  if (g_pool) {
    Segment *s = g_pool;
    g_pool = s->next;
    --g_pool_n;
    r = s;
  } else if (g_cold) {
    Segment *s = g_cold;
    g_cold = s->next;
    if (::VirtualAlloc(reinterpret_cast<char *>(s) + ps, kSegmentSize - ps,
                       MEM_COMMIT, PAGE_READWRITE)) {
      os_account_add(kSegmentSize - ps);
      g_os_maps.fetch_add(1, std::memory_order_relaxed);
      r = s;
    } else {
      s->next = g_cold;
      g_cold = s;
    }
  } else {
    r = arena_take();
  }
  seg_unlock();
  return r;
}

/// @brief Декоммитит тело сегмента (первая страница остаётся) и кладёт в cold.
inline void seg_decommit_to_cold(Segment *s) noexcept {
  const std::size_t ps = page_size();
  ::VirtualFree(reinterpret_cast<char *>(s) + ps, kSegmentSize - ps,
                MEM_DECOMMIT);
  os_account_sub(kSegmentSize - ps);
  g_os_unmaps.fetch_add(1, std::memory_order_relaxed);
  seg_lock();
  s->next = g_cold;
  g_cold = s;
  seg_unlock();
}

/// @brief Возвращает пустой сегмент в пул (или декоммитит, если пул полон).
inline void seg_free(Segment *s) noexcept {
  s->magic = 0; // устаревшие free() по этому адресу будут проигнорированы
  seg_lock();
  if (g_pool_n < kPoolMax) {
    s->next = g_pool;
    g_pool = s;
    ++g_pool_n;
    seg_unlock();
    return;
  }
  seg_unlock();
  seg_decommit_to_cold(s);
}

/// @brief Сжимает пул до keep сегментов.
inline void pool_trim(std::size_t keep) noexcept {
  for (;;) {
    Segment *s = nullptr;
    seg_lock();
    if (g_pool_n > keep) {
      s = g_pool;
      g_pool = s->next;
      --g_pool_n;
    }
    seg_unlock();
    if (!s)
      return;
    seg_decommit_to_cold(s);
  }
}

/// @brief Определяет класс размера для запрошенного объема байт.
inline std::size_t classify(std::size_t size) noexcept {
  if (size == 0)
    return 0;
  if (size > kSmallMax)
    return kLargeClass;
  return (size + kAlign - 1) / kAlign - 1;
}

/// @brief Возвращает реальный размер блока для заданного индекса класса.
inline std::size_t block_size_of(std::size_t ci) noexcept {
  return (ci + 1) * kAlign;
}

/// @brief Определяет указатель на сегмент по адресу блока памяти.
inline Segment *segment_of(const void *p) noexcept {
  std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(p);
  std::uintptr_t base = addr & ~(static_cast<std::uintptr_t>(kSegmentSize) - 1);
  auto *seg = reinterpret_cast<Segment *>(base);
  if (seg->magic != kSegmentMagic && seg->magic != kLargeMagic)
    return nullptr;
  return seg;
}

/// @brief Вычисляет начало конкретного блока внутри сегмента.
inline char *block_start(Segment *seg, void *p) noexcept {
  char *first = reinterpret_cast<char *>(seg) + kHeader;
  std::size_t off = static_cast<std::size_t>(static_cast<char *>(p) - first);
  std::size_t idx = static_cast<std::size_t>(
      (static_cast<std::uint64_t>(off) * seg->reserved) >> 32);
  return first + idx * seg->block_size;
}

// ===========================================================================
// Large-блоки (кэш по бакетам)
// ===========================================================================
/// @brief Бакет для кэширования крупных блоков памяти.
struct alignas(64) LargeBucket {
  std::atomic<int> lock{0};
  Segment *head = nullptr;
  std::size_t count = 0;
};

inline LargeBucket g_large[kLargeBuckets];
inline std::atomic<std::size_t> g_large_bytes{0};
inline std::atomic<std::size_t> g_large_hot{0};

/// @brief Захватывает мьютекс бакета крупных блоков.
inline void bucket_lock(LargeBucket &b) noexcept {
  unsigned spins = 0;
  for (;;) {
    if (!b.lock.exchange(1, std::memory_order_acquire))
      return;
    while (b.lock.load(std::memory_order_relaxed)) {
      if (++spins < 1024)
        _mm_pause();
      else
        ::SwitchToThread();
    }
  }
}
inline std::size_t bucket_cap(std::size_t total) noexcept {
  std::size_t c = kLargeBucketBudget / total;
  return c < kLargePerBucket
             ? kLargePerBucket
             : (c > kLargePerBucketMax ? kLargePerBucketMax : c);
}
/// @brief Освобождает мьютекс бакета крупных блоков.
inline void bucket_unlock(LargeBucket &b) noexcept {
  b.lock.store(0, std::memory_order_release);
}

/// @brief Округляет размер крупного блока до стандартного значения бакета.
inline std::size_t large_round(std::size_t n, std::size_t &idx) noexcept {
  if (n <= kLargeMinBucket) {
    idx = 0;
    return kLargeMinBucket;
  }
  std::size_t m = 0;
  for (std::size_t x = n - 1; x >>= 1;)
    ++m;
  if (m > 24) {
    idx = kLargeBuckets;
    return n;
  }
  std::size_t step = std::size_t(1) << (m - 2);
  std::size_t k = (n + step - 1) / step;
  idx = 1 + (m - 14) * 4 + (k - 5);
  return k * step;
}

/// @brief Извлекает крупный блок из кэш-бакета.
inline Segment *large_pop(std::size_t idx) noexcept {
  LargeBucket &b = g_large[idx];
  bucket_lock(b);
  Segment *s = b.head;
  if (s) {
    b.head = s->next;
    b.count--;
    g_large_bytes.fetch_sub(s->total_bytes, std::memory_order_relaxed);
    if (s->reserved & kFlagHot)
      g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
  }
  bucket_unlock(b);
  if (s) {
    s->next = nullptr;
    s->reserved = 0;
  }
  return s;
}

/// @brief Возвращает крупный блок в кэш или освобождает ОС.
inline void large_release(Segment *seg) noexcept {
  std::size_t idx = seg->block_size;
  std::size_t total = seg->total_bytes;
  if (idx >= kLargeBuckets ||
      g_large_bytes.load(std::memory_order_relaxed) + total > kLargeCacheMax) {
    os_free(seg, total);
    return;
  }
  LargeBucket &b = g_large[idx];
  bucket_lock(b);
  if (b.count >= bucket_cap(total)) {
    bucket_unlock(b);
    os_free(seg, total);
    return;
  }
  seg->reserved = kFlagHot;
  seg->next = b.head;
  b.head = seg;
  b.count++;
  g_large_bytes.fetch_add(total, std::memory_order_relaxed);
  g_large_hot.fetch_add(total, std::memory_order_relaxed);
  bucket_unlock(b);
}

/// @brief Очищает неиспользуемую физическую память в кэше крупных блоков.
inline void pm_large_trim() noexcept {
  std::size_t ps = page_size();
  for (std::size_t i = 0; i < kLargeBuckets; ++i) {
    LargeBucket &b = g_large[i];
    bucket_lock(b);
    for (Segment *s = b.head; s; s = s->next) {
      if (s->reserved & kFlagHot) {
        if (s->total_bytes > ps)
          os_advise_free(reinterpret_cast<char *>(s) + ps, s->total_bytes - ps);
        s->reserved &= ~kFlagHot;
        g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
      }
    }
    bucket_unlock(b);
  }
}

/// @brief Полностью освобождает кэш крупных блоков.
inline void pm_large_release() noexcept {
  for (std::size_t i = 0; i < kLargeBuckets; ++i) {
    LargeBucket &b = g_large[i];
    bucket_lock(b);
    Segment *list = b.head;
    b.head = nullptr;
    b.count = 0;
    for (Segment *s = list; s; s = s->next) {
      g_large_bytes.fetch_sub(s->total_bytes, std::memory_order_relaxed);
      if (s->reserved & kFlagHot)
        g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
    }
    bucket_unlock(b);
    while (list) {
      Segment *next = list->next;
      os_free(list, list->total_bytes);
      list = next;
    }
  }
}

/// @brief Выделяет крупный блок памяти.
inline void *large_alloc(std::size_t size, std::size_t alignment) noexcept {
  std::size_t offset = align_up(kHeader, alignment);
  if (offset >= kSegmentSize)
    return nullptr;
  std::size_t ps = page_size();
  if (size > SIZE_MAX - offset - ps)
    return nullptr;

  std::size_t idx;
  std::size_t total = align_up(large_round(offset + size, idx), ps);

  g_large_allocs.fetch_add(1, std::memory_order_relaxed);
  if (idx < kLargeBuckets) {
    Segment *c = large_pop(idx);
    if (c) {
      g_large_hits.fetch_add(1, std::memory_order_relaxed);
      return reinterpret_cast<char *>(c) + offset;
    }
  }

  void *raw = os_alloc_aligned(total, kSegmentSize);
  if (!raw)
    return nullptr;

  auto *seg = new (raw) Segment{};
  seg->magic = kLargeMagic;
  seg->size_class = static_cast<std::uint16_t>(kLargeClass);
  seg->block_size = static_cast<std::uint32_t>(idx);
  seg->reserved = kFlagFresh;
  seg->total_bytes = total;
  return static_cast<char *>(raw) + offset;
}

// ===========================================================================
// Small-куча
// ===========================================================================
inline void list_push_front(Segment *&head, Segment *s) noexcept {
  s->prev = nullptr;
  s->next = head;
  if (head)
    head->prev = s;
  head = s;
}

inline void list_unlink(Segment *&head, Segment *s) noexcept {
  if (s->prev)
    s->prev->next = s->next;
  else
    head = s->next;
  if (s->next)
    s->next->prev = s->prev;
  s->next = s->prev = nullptr;
}

inline void full_unlink(ThreadHeap &h, std::size_t ci, Segment *s) noexcept {
  if (h.scan[ci] == s)
    h.scan[ci] = s->next;
  list_unlink(h.full[ci], s);
}

/// @brief Переносит освобожденные из других потоков блоки в локальный список.
inline void drain(Segment *s) noexcept {
  if (!s->remote_free.load(std::memory_order_relaxed))
    return; // без lock-prefixed инструкции
  FreeNode *r = s->remote_free.exchange(nullptr, std::memory_order_acquire);
  if (!r)
    return;
  std::uint32_t n = 1;
  FreeNode *tail = r;
  while (tail->next) {
    tail = tail->next;
    ++n;
  }
  tail->next = s->free_list;
  s->free_list = r;
  s->used -= n;
}

inline bool has_space(const Segment *s) noexcept {
  return s->free_list != nullptr ||
         s->bump + s->block_size <= kSegmentSize;
}

/// @brief Лениво нарезает пачку блоков из bump-области в free_list.
inline void carve(Segment *s) noexcept {
  const std::uint32_t bs = s->block_size;
  std::uint32_t cur = s->bump;
  if (cur + bs > kSegmentSize)
    return;
  char *base = reinterpret_cast<char *>(s);
  const std::uint32_t stop = cur + static_cast<std::uint32_t>(kCarveBytes);
  auto *first = reinterpret_cast<FreeNode *>(base + cur);
  FreeNode *last = first;
  cur += bs;
  while (cur < stop && cur + bs <= kSegmentSize) {
    auto *n = reinterpret_cast<FreeNode *>(base + cur);
    last->next = n;
    last = n;
    cur += bs;
  }
  last->next = s->free_list;
  s->free_list = first;
  s->bump = cur;
}

/// @brief Освобождает кучу потока при его завершении.
inline void heap_release(ThreadHeap &h) noexcept {
  h.dead = true;
#ifdef PM_STATS
  g_dead_alloc.fetch_add(h.n_alloc, std::memory_order_relaxed);
  g_dead_free.fetch_add(h.n_free, std::memory_order_relaxed);
  g_dead_remote.fetch_add(h.n_remote, std::memory_order_relaxed);
  h.n_alloc = h.n_free = h.n_remote = 0;
#endif
  for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
    for (int pass = 0; pass < 2; ++pass) {
      Segment *s = pass == 0 ? h.avail[ci] : h.full[ci];
      while (s) {
        Segment *next = s->next;
        drain(s);
        if (s->used == 0) {
          seg_free(s);
        } else {
          s->flags = 0;
          s->prev = nullptr;
          s->owner.store(0, std::memory_order_release);
          Segment *head = g_abandoned.load(std::memory_order_relaxed);
          do {
            s->next = head;
          } while (!g_abandoned.compare_exchange_weak(
              head, s, std::memory_order_release, std::memory_order_relaxed));
        }
        s = next;
      }
    }
    h.avail[ci] = nullptr;
    h.full[ci] = nullptr;
    h.active[ci] = nullptr;
    h.scan[ci] = nullptr;
  }
}

/// @brief FLS-колбэк: вызывается при завершении потока.
inline void NTAPI fls_cleanup(void *p) noexcept {
  if (p)
    heap_release(*static_cast<ThreadHeap *>(p));
}

inline DWORD fls_index() noexcept {
  static const DWORD idx = ::FlsAlloc(&fls_cleanup);
  return idx;
}

/// @brief Регистрирует кучу потока для очистки при выходе (медленный путь).
inline void ensure_registered(ThreadHeap &h) noexcept {
  if (t_reg)
    return;
  t_reg = true;
  DWORD i = fls_index();
  if (i != FLS_OUT_OF_INDEXES)
    ::FlsSetValue(i, &h);
}

/// @brief Создает новый сегмент для кучи потока (кладёт в avail).
inline Segment *segment_new(ThreadHeap &h, std::size_t ci) noexcept {
  std::size_t bs = block_size_of(ci);
  if (kHeader + bs > kSegmentSize)
    return nullptr;

  void *raw = seg_alloc();
  if (!raw)
    return nullptr;

  auto *seg = new (raw) Segment{};
  seg->magic = kSegmentMagic;
  seg->size_class = static_cast<std::uint16_t>(ci);
  seg->flags = 0;
  seg->block_size = static_cast<std::uint32_t>(bs);
  seg->reserved = static_cast<std::uint32_t>(((1ull << 32) + bs - 1) / bs);
  seg->free_list = nullptr;
  seg->used = 0;
  seg->bump = static_cast<std::uint32_t>(kHeader);
  seg->total_bytes = kSegmentSize;
  seg->owner.store(cur_tid(), std::memory_order_relaxed);

  list_push_front(h.avail[ci], seg);
  return seg;
}

/// @brief Принимает заброшенные сегменты от завершившихся потоков.
inline void adopt_abandoned(ThreadHeap &h) noexcept {
  if (!g_abandoned.load(std::memory_order_relaxed))
    return;
  Segment *list = g_abandoned.exchange(nullptr, std::memory_order_acquire);
  const std::uintptr_t me = cur_tid();
  while (list) {
    Segment *next = list->next;
    list->owner.store(me, std::memory_order_release);
    drain(list);
    if (list->used == 0) {
      seg_free(list);
    } else {
      std::size_t ci = list->size_class;
      if (has_space(list)) {
        list->flags = 0;
        list_push_front(h.avail[ci], list);
      } else {
        list->flags = kSegInFull;
        list_push_front(h.full[ci], list);
      }
    }
    list = next;
  }
}

/// @brief Подбирает следующий сегмент: avail -> ограниченный просмотр full ->
/// adopt -> новый.
inline Segment *pick_segment(ThreadHeap &h, std::size_t ci) noexcept {
  if (h.avail[ci])
    return h.avail[ci];

  Segment *c = h.scan[ci] ? h.scan[ci] : h.full[ci];
  for (std::size_t i = 0; c && i < kFullScan; ++i) {
    Segment *nx = c->next;
    if (c->remote_free.load(std::memory_order_relaxed)) {
      drain(c);
      if (c->free_list) {
        full_unlink(h, ci, c);
        c->flags &= static_cast<std::uint16_t>(~kSegInFull);
        list_push_front(h.avail[ci], c);
        h.scan[ci] = nx;
        return c;
      }
    }
    c = nx;
  }
  h.scan[ci] = c; // nullptr -> следующий раз с головы

  adopt_abandoned(h);
  if (h.avail[ci])
    return h.avail[ci];
  return segment_new(h, ci);
}

/// @brief Медленный путь malloc для small-блоков.
PM_NOINLINE inline void *malloc_refill(ThreadHeap &h, std::size_t ci) noexcept {
  if (h.dead) [[unlikely]]
    return large_alloc(block_size_of(ci), kAlign);
  ensure_registered(h);

  Segment *s = h.active[ci];
  for (;;) {
    if (s) {
      if (!s->free_list)
        drain(s);
      if (!s->free_list)
        carve(s);
      if (FreeNode *n = s->free_list) {
        s->free_list = n->next;
        s->used++;
        PM_STAT(h.n_alloc++);
        h.active[ci] = s;
        return n;
      }
      // сегмент исчерпан -> в full
      if (h.active[ci] == s)
        h.active[ci] = nullptr;
      list_unlink(h.avail[ci], s);
      s->flags |= kSegInFull;
      list_push_front(h.full[ci], s);
    }
    s = pick_segment(h, ci);
    if (!s)
      return nullptr;
  }
}

/// @brief Выделяет блок памяти заданного размера.
inline void *pm_malloc(std::size_t size) noexcept;

PM_NOINLINE inline void *malloc_slow(std::size_t size) noexcept {
  if (size == 0)
    return pm_malloc(1);
  return large_alloc(size, kAlign);
}

inline void *pm_malloc(std::size_t size) noexcept {
  if (size - 1 >= kSmallMax) [[unlikely]] // 0 и > 2KB
    return malloc_slow(size);

  const std::size_t ci = (size - 1) / kAlign;
  ThreadHeap &h = t_heap;

  if (Segment *seg = h.active[ci]) [[likely]] {
    if (FreeNode *node = seg->free_list) [[likely]] {
      seg->free_list = node->next;
      seg->used++;
      PM_STAT(h.n_alloc++);
      return node;
    }
  }
  return malloc_refill(h, ci);
}

/// @brief Возвращает полезный размер выделенного блока памяти.
inline std::size_t pm_usable_size(void *p) noexcept {
  if (!p)
    return 0;
  Segment *seg = segment_of(p);
  if (!seg)
    return 0;
  char *end;
  if (seg->magic == kLargeMagic) {
    end = reinterpret_cast<char *>(seg) + seg->total_bytes;
  } else {
    end = block_start(seg, p) + seg->block_size;
  }
  return static_cast<std::size_t>(end - static_cast<char *>(p));
}

PM_NOINLINE inline void free_slow(void *p, Segment *seg) noexcept {
  (void)p;
  if (seg->magic == kLargeMagic)
    large_release(seg);
  // иначе: чужой/устаревший указатель - игнорируем
}

PM_NOINLINE inline void free_remote_cold(Segment *seg, FreeNode *node) noexcept {
  PM_STAT(t_heap.n_remote++);
  FreeNode *head = seg->remote_free.load(std::memory_order_relaxed);
  do {
    node->next = head;
  } while (!seg->remote_free.compare_exchange_weak(
      head, node, std::memory_order_release, std::memory_order_relaxed));
}

/// @brief В сегмент из full вернулся блок - переносим его в avail.
PM_NOINLINE inline void free_relink(Segment *seg) noexcept {
  ThreadHeap &h = t_heap;
  std::size_t ci = seg->size_class;
  full_unlink(h, ci, seg);
  seg->flags &= static_cast<std::uint16_t>(~kSegInFull);
  list_push_front(h.avail[ci], seg);
}

/// @brief Освобождает выделенный блок памяти.
/// Все указатели small-блоков обязаны быть началом блока
/// (pm_malloc_aligned для small гарантирует это).
inline void pm_free(void *p) noexcept {
  if (!p) [[unlikely]]
    return;

  auto *seg = reinterpret_cast<Segment *>(
      reinterpret_cast<std::uintptr_t>(p) &
      ~(static_cast<std::uintptr_t>(kSegmentSize) - 1));
  if (seg->magic != kSegmentMagic) [[unlikely]] {
    free_slow(p, seg);
    return;
  }

  auto *node = static_cast<FreeNode *>(p);
  if (seg->owner.load(std::memory_order_relaxed) == cur_tid()) [[likely]] {
    FreeNode *fl = seg->free_list;
    if (!fl && (seg->flags & kSegInFull)) [[unlikely]]
      free_relink(seg);
    node->next = fl;
    seg->free_list = node;
    seg->used--;
    PM_STAT(t_heap.n_free++);
  } else {
    free_remote_cold(seg, node);
  }
}

/// @brief Выделяет память под массив с обнулением.
inline void *pm_calloc(std::size_t n, std::size_t size) noexcept {
  if (size != 0 && n > SIZE_MAX / size)
    return nullptr;
  std::size_t total = n * size;
  void *p = pm_malloc(total);
  if (!p)
    return nullptr;
  Segment *seg = segment_of(p);
  if (seg && seg->magic == kLargeMagic && (seg->reserved & kFlagFresh))
    return p;
  std::memset(p, 0, total);
  return p;
}

/// @brief Изменяет размер ранее выделенного блока памяти.
inline void *pm_realloc(void *p, std::size_t new_size) noexcept {
  if (!p)
    return pm_malloc(new_size);
  if (new_size == 0) {
    pm_free(p);
    return nullptr;
  }

  std::size_t old_size = pm_usable_size(p);
  if (new_size <= old_size) {
    if (new_size >= old_size / 2)
      return p;
    Segment *seg = segment_of(p);
    if (seg && seg->magic == kSegmentMagic &&
        classify(new_size) == seg->size_class)
      return p;
  }

  void *np = pm_malloc(new_size);
  if (!np)
    return nullptr;
  std::size_t copy = old_size < new_size ? old_size : new_size;
  std::memcpy(np, p, copy);
  pm_free(p);
  return np;
}

/// @brief Выделяет выровненную память.
/// alignment <= 64: размер округляется до кратного alignment, блоки лежат на
/// kHeader + k*bs (kHeader кратен 64), значит выровнены без смещения указателя.
inline void *pm_malloc_aligned(std::size_t size,
                               std::size_t alignment) noexcept {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0)
    return nullptr;
  if (alignment <= kAlign)
    return pm_malloc(size);
  if (size == 0)
    size = 1;
  if (alignment <= 64) {
    if (size > SIZE_MAX - alignment)
      return nullptr;
    return pm_malloc(align_up(size, alignment));
  }
  return large_alloc(size, alignment);
}

/// @brief Освобождает выровненную память.
inline void pm_free_aligned(void *p) noexcept { pm_free(p); }

/// @brief Запускает сборку мусора и освобождение пустых сегментов.
inline void pm_collect() noexcept {
  ThreadHeap &h = t_heap;
  for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
    for (int pass = 0; pass < 2; ++pass) {
      Segment *s = pass == 0 ? h.avail[ci] : h.full[ci];
      while (s) {
        Segment *nx = s->next;
        drain(s);
        if (s->used == 0) {
          if (pass == 0)
            list_unlink(h.avail[ci], s);
          else
            full_unlink(h, ci, s);
          if (h.active[ci] == s)
            h.active[ci] = nullptr;
          seg_free(s);
        } else if (pass == 1 && s->free_list) {
          full_unlink(h, ci, s);
          s->flags &= static_cast<std::uint16_t>(~kSegInFull);
          list_push_front(h.avail[ci], s);
        }
        s = nx;
      }
    }
    h.scan[ci] = nullptr;
  }
  pool_trim(kPoolKeepOnCollect);
  pm_large_trim();
}

/// @brief Глобальная статистика аллокатора.
struct Stats {
  std::size_t os_bytes;
  std::size_t os_peak_bytes;
  std::size_t large_cache_bytes;
  std::size_t large_cache_hot;
  std::uint64_t os_maps;
  std::uint64_t os_unmaps;
  std::uint64_t large_allocs;
  std::uint64_t large_cache_hits;
  std::uint64_t exited_allocs;
  std::uint64_t exited_frees;
  std::uint64_t exited_remote_frees;
};

/// @brief Возвращает текущую глобальную статистику аллокатора.
inline Stats pm_stats() noexcept {
  Stats s{};
  s.os_bytes = g_os_bytes.load(std::memory_order_relaxed);
  s.os_peak_bytes = g_os_peak.load(std::memory_order_relaxed);
  s.large_cache_bytes = g_large_bytes.load(std::memory_order_relaxed);
  s.large_cache_hot = g_large_hot.load(std::memory_order_relaxed);
  s.os_maps = g_os_maps.load(std::memory_order_relaxed);
  s.os_unmaps = g_os_unmaps.load(std::memory_order_relaxed);
  s.large_allocs = g_large_allocs.load(std::memory_order_relaxed);
  s.large_cache_hits = g_large_hits.load(std::memory_order_relaxed);
  s.exited_allocs = g_dead_alloc.load(std::memory_order_relaxed);
  s.exited_frees = g_dead_free.load(std::memory_order_relaxed);
  s.exited_remote_frees = g_dead_remote.load(std::memory_order_relaxed);
  return s;
}

/// @brief Статистика потока.
struct ThreadStats {
  std::size_t segments;
  std::size_t reserved_bytes;
  std::size_t live_blocks;
  std::size_t live_bytes;
  double utilization;
  std::uint64_t allocs;
  std::uint64_t frees;
  std::uint64_t remote_frees;
};

/// @brief Возвращает статистику текущего потока.
inline ThreadStats pm_thread_stats() noexcept {
  ThreadStats t{};
  ThreadHeap &h = t_heap;
  for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
    for (int pass = 0; pass < 2; ++pass) {
      for (Segment *s = pass == 0 ? h.avail[ci] : h.full[ci]; s; s = s->next) {
        drain(s);
        ++t.segments;
        t.live_blocks += s->used;
        t.live_bytes += static_cast<std::size_t>(s->used) * s->block_size;
      }
    }
  }
  t.reserved_bytes = t.segments * kSegmentSize;
  t.utilization =
      t.reserved_bytes ? double(t.live_bytes) / double(t.reserved_bytes) : 0.0;
#ifdef PM_STATS
  t.allocs = h.n_alloc;
  t.frees = h.n_free;
  t.remote_frees = h.n_remote;
#endif
  return t;
}

/// @brief Обёртка аллокатора для стандартных контейнеров C++.
template <typename T> struct pmallocator_cpp {
  using value_type = T;

  pmallocator_cpp() noexcept = default;
  template <typename U> pmallocator_cpp(const pmallocator_cpp<U> &) noexcept {}

  T *allocate(std::size_t n) {
    if (n > SIZE_MAX / sizeof(T))
      throw std::bad_alloc();
    void *p = alignof(T) > kAlign ? pm_malloc_aligned(n * sizeof(T), alignof(T))
                                  : pm_malloc(n * sizeof(T));
    if (!p)
      throw std::bad_alloc();
    return static_cast<T *>(p);
  }

  void deallocate(T *p, std::size_t) noexcept { pm_free(p); }

  template <typename U>
  bool operator==(const pmallocator_cpp<U> &) const noexcept {
    return true;
  }
  template <typename U>
  bool operator!=(const pmallocator_cpp<U> &) const noexcept {
    return false;
  }
};
template <typename T, typename... Args>
[[nodiscard("Warn! ptr no returning!!")]] T *pm_new(Args &&...args) {
  void *raw = pm_malloc_aligned(sizeof(T), alignof(T)); // allocate raw memory
  if (!raw)
    return nullptr; // return nullptr if allocation failed
  try {
    return new (raw) T(
        std::forward<Args>(args)...); // placement new: construct object in-place
  } catch (...) {
    pm_free(raw); // constructor threw: release raw memory
    throw;
  }
}
template <typename T>
void pm_delete(T *&ptr, uint8_t is_nullptr_set = 0, uint8_t is_collect = 0) {
  if (!ptr)
    return;     // check if pointer is valid
  ptr->~T();    // explicitly call the destructor
  pm_free(ptr); // free memory back to pmalloc
  if (is_collect)
    pm_collect();
  if (is_nullptr_set)
    ptr = nullptr; // set nullptr
}
/*
 pptr - pmalloc pointer
 safe ptr detect - (UAF,DF,DP)
 Memory Leak comming soon...
*/
#if defined(_MSC_VER)
#include <intrin.h>
#define PPTR_RETADDR() _ReturnAddress()
#else
#define PPTR_RETADDR() __builtin_return_address(0)
#endif
#define free_mem(p) pm_free(p)
#define malloc_mem(p) pm_malloc(p)
#define malloc_mem_aligned(p, a) pm_malloc_aligned(p, a)
#define collect_mem() pm_collect()
struct site {
  void *base;
  unsigned long long rva;
  const char *path;
};
inline site locate(void *addr) {
#if defined(_WIN32)
  void *base = (void *)GetModuleHandleW(nullptr);
  return {base, (unsigned long long)((char *)addr - (char *)base), "app.exe"};
#else
  Dl_info di{};
  if (dladdr(addr, &di) && di.dli_fbase) {
    return {di.dli_fbase,
            (unsigned long long)((char *)addr - (char *)di.dli_fbase),
            di.dli_fname ? di.dli_fname : "app"};
  }
  return {nullptr, (unsigned long long)(uintptr_t)addr, "app"};
#endif
}
/*
 pptr - pmalloc pointer
 safe ptr detect - (UAF,DF,DP)
 Memory Leak comming soon...

 Drop-in replacement for the `namespace pptr { ... }` block inside
 namespace pmalloc.

 Needed ABOVE this block (top of pmalloc_win.hpp / pmalloc_posix.hpp):
   <atomic> <array> <cstdint> <cstdio> <cstdlib> <memory> <new> <thread>
   <type_traits> <immintrin.h>
   POSIX:   <dlfcn.h>        (glibc < 2.34: link with -ldl)
   Windows: <windows.h> <intrin.h>
 Needed from the allocator: malloc_mem(size_t), free_mem(void*), collect_mem()

 Build with -g so the printed rva can be resolved:
   addr2line -fCe ./app 0x<rva>
   llvm-symbolizer --relative-address --obj=./app 0x<rva>
*/

#ifndef PPTR_RETADDR
#if defined(_MSC_VER) && !defined(__clang__)
#define PPTR_RETADDR() _ReturnAddress()
#else
#define PPTR_RETADDR() __builtin_return_address(0)
#endif
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define PPTR_COLD __declspec(noinline)
#else
#define PPTR_COLD __attribute__((noinline, cold))
#endif

namespace pptr {
constexpr uint64_t max_ptrs = 4096;
constexpr uint32_t empty_slot = 0xFFFFFFFFu;
inline std::atomic<bool> warn_double_free{true};

inline void cpu_relax() {
#if (defined(_MSC_VER) || defined(__clang__)) &&                               \
    (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) ||             \
     defined(__i386__))
  _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield");
#else
  std::this_thread::yield();
#endif
}

inline uint32_t get_thread_id() {
  static std::atomic<uint32_t> counter{1};
  thread_local uint32_t id = counter.fetch_add(1, std::memory_order_relaxed);
  return id;
}

inline thread_local uint64_t tls_local_id = 0;
inline uint64_t set_id() {
  return (uint64_t(get_thread_id()) << 32) | uint32_t(++tls_local_id);
}

[[noreturn]] PPTR_COLD inline void report_uaf(uint64_t idx, uint64_t id,
                                              void *ra) {
  site s = locate(ra);
  std::fprintf(stderr,
               "pptr: UAF detected [ idx=%llu id=%llu, used from %p ]\n"
               "module base %p, rva 0x%llx\n"
               "check llvm-symbolizer --relative-address --obj=%s <rva>\n",
               (unsigned long long)idx, (unsigned long long)id, ra, s.base,
               s.rva, s.path);
  std::fflush(stderr);
  std::abort();
}

PPTR_COLD inline void report_double_free(void *ra, void *p) {
  if (!warn_double_free.load(std::memory_order_relaxed))
    return;
  site s = locate(ra);
  std::fprintf(
      stderr,
      "pptr: Warn! After del call to Deleted pointer (Double Free) detected! "
      "return false rva=0x%llx module_stack_base=%p ptr=%p\n",
      s.rva, s.base, p);
}

struct alignas(64) slot {
  std::atomic<void *> addr{nullptr};
  std::atomic<uint64_t> id{0};
  std::atomic<uint32_t> pins{0};
  std::atomic<uint32_t> next_free{empty_slot};
};

struct ptr_data {
  alignas(64) std::atomic<uint64_t> free_head{0};
  std::array<slot, max_ptrs> slots{};

  ptr_data() {
    for (uint32_t i = 0; i + 1 < max_ptrs; ++i) {
      slots[i].next_free.store(i + 1, std::memory_order_relaxed);
    }
    slots[max_ptrs - 1].next_free.store(empty_slot, std::memory_order_relaxed);
    free_head.store(0, std::memory_order_release);
  }

  uint32_t pop_slot() {
    uint64_t old_head = free_head.load(std::memory_order_acquire);
    while (true) {
      uint32_t idx = static_cast<uint32_t>(old_head);
      if (idx == empty_slot)
        return empty_slot;
      uint32_t next = slots[idx].next_free.load(std::memory_order_relaxed);
      uint64_t new_head =
          (uint64_t(static_cast<uint32_t>(old_head >> 32) + 1) << 32) | next;
      if (free_head.compare_exchange_weak(old_head, new_head,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
        return idx;
      }
    }
  }

  void push_slot(uint32_t idx) {
    uint64_t old_head = free_head.load(std::memory_order_relaxed);
    while (true) {
      uint32_t old_idx = static_cast<uint32_t>(old_head);
      slots[idx].next_free.store(old_idx, std::memory_order_relaxed);
      uint64_t new_head =
          (uint64_t(static_cast<uint32_t>(old_head >> 32) + 1) << 32) | idx;
      if (free_head.compare_exchange_weak(old_head, new_head,
                                          std::memory_order_release,
                                          std::memory_order_relaxed)) {
        return;
      }
    }
  }
};

inline ptr_data ps;

struct tls_cache {
  static constexpr uint32_t cap = 8;
  uint32_t slots[cap]{};
  uint32_t count = 0;

  ~tls_cache() {
    while (count > 0) {
      ps.push_slot(slots[--count]);
    }
  }
};

// Function-local thread_local: inline variable with non-trivial TLS init/dtor
// produces duplicate TLS init symbols across TUs on MinGW/GCC.
inline tls_cache &tls_free_cache() noexcept {
  static thread_local tls_cache cache;
  return cache;
}

inline uint32_t alloc_slot() {
  tls_cache &tf = tls_free_cache();
  if (tf.count > 0) {
    return tf.slots[--tf.count];
  }
  return ps.pop_slot();
}

inline void free_slot(uint32_t idx) {
  tls_cache &tf = tls_free_cache();
  if (tf.count < tls_cache::cap) {
    tf.slots[tf.count++] = idx;
    return;
  }
  ps.push_slot(idx);
}

struct tls_garbage {
  void *head = nullptr;
  uint32_t count = 0;

  void flush() {
    void *curr = head;
    while (curr) {
      void *next = *static_cast<void **>(curr);
      free_mem(curr);
      curr = next;
    }
    head = nullptr;
    count = 0;
  }

  ~tls_garbage() { flush(); }
};

inline tls_garbage &tls_garb() noexcept {
  static thread_local tls_garbage garb;
  return garb;
}

inline void flush_garbage() { tls_garb().flush(); }

template <typename T> struct handle {
  T *p = nullptr;
  uint64_t idx = 0;
  uint64_t id = 0;

  bool valid() const {
    if (!p || id == 0 || idx >= max_ptrs)
      return false;
    const slot &s = ps.slots[idx];
    return s.id.load(std::memory_order_acquire) == id &&
           s.addr.load(std::memory_order_acquire) == static_cast<void *>(p);
  }

  T *get() const { return valid() ? p : nullptr; }

  T *operator->() const {
    T *r = get();
    if (!r)
      report_uaf(idx, id, PPTR_RETADDR());
    return r;
  }

  explicit operator bool() const { return valid(); }
  bool operator==(std::nullptr_t) const { return !valid(); }
  bool operator!=(std::nullptr_t) const { return valid(); }
};

// ---- pin_guard ------------------------------------------------------------
// Pin protocol (Dekker style, needs seq_cst on both sides):
//   reader: pins++            ; load id
//   del   : CAS id -> 0       ; load pins
// With weaker orders both sides may read stale values on weakly ordered
// CPUs and the object would be freed under a reader.
template <typename T> class pin_guard {
  T *p_ = nullptr;
  uint64_t idx_ = 0;

public:
  explicit pin_guard(const handle<T> &h) {
    if (!h.p || h.id == 0 || h.idx >= max_ptrs)
      return;

    slot &s = ps.slots[h.idx];
    if (s.id.load(std::memory_order_acquire) != h.id)
      return;

    s.pins.fetch_add(1, std::memory_order_seq_cst);
    if (s.id.load(std::memory_order_seq_cst) == h.id &&
        s.addr.load(std::memory_order_acquire) == static_cast<void *>(h.p)) {
      p_ = h.p;
      idx_ = h.idx;
    } else {
      s.pins.fetch_sub(1, std::memory_order_release);
    }
  }

  ~pin_guard() {
    if (p_)
      ps.slots[idx_].pins.fetch_sub(1, std::memory_order_release);
  }

  pin_guard(const pin_guard &) = delete;
  pin_guard &operator=(const pin_guard &) = delete;
  pin_guard(pin_guard &&o) noexcept : p_(o.p_), idx_(o.idx_) { o.p_ = nullptr; }

  explicit operator bool() const { return p_ != nullptr; }
  T *operator->() const { return p_; }
  T &operator*() const { return *p_; }
};

template <typename T, typename... Args> handle<T> ptr(Args &&...args) {
  uint32_t k = alloc_slot();
  if (k == empty_slot)
    return {};

  constexpr size_t alloc_size =
      sizeof(T) < sizeof(void *) ? sizeof(void *) : sizeof(T);
  void *mem = malloc_mem_aligned(alloc_size, alignof(T));
  if (!mem) {
    free_slot(k);
    return {};
  }

  T *obj;
  try {
    obj = std::construct_at(static_cast<T *>(mem), std::forward<Args>(args)...);
  } catch (...) {
    free_mem(mem);
    free_slot(k);
    throw;
  }

  uint64_t id = set_id();
  slot &s = ps.slots[k];
  s.addr.store(mem, std::memory_order_release);
  s.id.store(id, std::memory_order_release);
  return {obj, k, id};
}

// NOTE: calling del() on an object this same thread has pinned waits forever.
template <typename T>
bool del(handle<T> &h, uint8_t is_nullptr_set = 0, uint8_t is_collect = 0) {
  if (!h.p || h.id == 0 || h.idx >= max_ptrs)
    return false;

  slot &s = ps.slots[h.idx];
  uint64_t expected = h.id;
  if (!s.id.compare_exchange_strong(expected, 0, std::memory_order_seq_cst,
                                    std::memory_order_seq_cst)) {
    report_double_free(PPTR_RETADDR(), h.get());
    return false;
  }
  for (uint32_t spins = 0; s.pins.load(std::memory_order_seq_cst) != 0;
       ++spins) {
    if (spins < 1024)
      cpu_relax();
    else
      std::this_thread::yield();
  }

  T *obj = h.p;
  if constexpr (!std::is_trivially_destructible_v<T>) {
    obj->~T();
  }
  s.addr.store(nullptr, std::memory_order_release);
  free_slot(static_cast<uint32_t>(h.idx));

  void *mem = static_cast<void *>(obj);
  tls_garbage &garb = tls_garb();
  *static_cast<void **>(mem) = garb.head;
  garb.head = mem;

  if (++garb.count >= 512) {
    flush_garbage();
  }

  if (is_collect) {
    flush_garbage();
    collect_mem();
  }

  if (is_nullptr_set)
    h = {};
  return true;
}
} // namespace pptr
/*
pmalloc::ptype safe  types
*/
[[noreturn]] PPTR_COLD inline void overflow_TA(void *ra) noexcept {
  site s = locate(ra);
  std::fprintf(stderr,
               "ptype::arithmetic overflow! [used from %p]\n"
               "module base %p, rva 0x%llx\n"
               "check llvm-symbolizer --relative-address --obj=%s <rva>\n",
               ra, s.base, s.rva, s.path);
  std::fflush(stderr);
  std::abort();
}
namespace ptype {
template <typename T, std::size_t N> struct alignas(64) arr_t {
  T arr[N]{};

  [[noreturn]] PPTR_COLD static void report_oob(std::size_t idx,
                                                void *ra) noexcept {
    auto s = locate(ra);
    std::fprintf(stderr,
                 "parray: OOB detected [ index=%zu, size=%zu, rva=0x%llx ]\n",
                 idx, N, s.rva);
    std::fflush(stderr);
    std::abort();
  }

  T &operator[](std::size_t index) noexcept {
    if (index >= N) [[unlikely]]
      report_oob(index, PPTR_RETADDR());
    return arr[index];
  }

  const T &operator[](std::size_t index) const noexcept {
    if (index >= N) [[unlikely]]
      report_oob(index, PPTR_RETADDR());
    return arr[index];
  }

  // T& operator=(std::size_t index,T data) noexcept {
  //     if (index >= N) [[unlikely]] report_oob(index, PPTR_RETADDR());
  //     arr[index] = data;
  // }
  static constexpr std::size_t size() noexcept { return N; }
  T *data() noexcept { return arr; }
  constexpr T *begin() noexcept { return arr; }
  constexpr T *end() noexcept { return arr + N; }

  constexpr const T *begin() const noexcept { return arr; }
  constexpr const T *end() const noexcept { return arr + N; }
  const T *data() const noexcept { return arr; }
};

// Global unique generation source: old ref must never match a recreated vec
// at the same address (generation ABA).
inline std::atomic<std::size_t> g_vec_gen{1};
inline std::size_t next_gen() noexcept {
    return g_vec_gen.fetch_add(1, std::memory_order_relaxed);
}

// Replacement for ptype::vec_t: .
template <typename T, std::size_t InlineCap = 32> struct alignas(64) vec_t {
    std::size_t m_gen = next_gen();

    struct ref {
        [[noreturn]] PPTR_COLD inline void report_uaf(uint64_t idx, uint64_t id,
            void* ra) const {
            site s = locate(ra);
            std::fprintf(stderr,
                "ptype::vec_t: UAF detected [ idx=%llu id=%llu, used from %p ]\n"
                "module base %p, rva 0x%llx\n"
                "check llvm-symbolizer --relative-address --obj=%s <rva>\n",
                (unsigned long long)idx, (unsigned long long)id, ra, s.base,
                s.rva, s.path);
            std::fflush(stderr);
            std::abort();
        }
        vec_t* v;
        std::size_t i, gen;
        T& get() const {
            if (gen != v->m_gen) [[unlikely]]
                report_uaf(i, gen, PPTR_RETADDR());
            if (i >= v->m_len) [[unlikely]]
                report_oob(i, v->m_len, PPTR_RETADDR());
            return v->ptr[i];
        }
    };

    static constexpr bool kTrivial = std::is_trivially_copyable_v<T>;

    alignas(T) unsigned char m_inline[InlineCap * sizeof(T)];
    T* ptr = inline_buf();
    std::size_t m_capacity = InlineCap;
    std::size_t m_len = 0;

    T* inline_buf() noexcept { return std::launder(reinterpret_cast<T*>(m_inline)); }
    const T* inline_buf() const noexcept {
        return std::launder(reinterpret_cast<const T*>(m_inline));
    }
    bool on_heap() const noexcept { return ptr != inline_buf(); }

    // ---- helpers -----------------------------------------------------------
    static void destroy_range(T* p, std::size_t n) noexcept {
        if constexpr (!std::is_trivially_destructible_v<T>)
            for (std::size_t i = 0; i < n; ++i)
                std::destroy_at(p + i);
    }
    // move (or copy when move may throw) n elements into raw dst and destroy
    // the sources; on exception destroys already-built dst elements and
    // rethrows (sources stay alive, possibly moved-from)
    static void relocate(T* dst, T* src, std::size_t n) {
        if constexpr (kTrivial) {
            if (n)
                std::memcpy(dst, src, n * sizeof(T));
        }
        else {
            std::size_t built = 0;
            try {
                for (; built < n; ++built) {
                    if constexpr (std::is_nothrow_move_constructible_v<T> ||
                                  !std::is_copy_constructible_v<T>)
                        std::construct_at(dst + built, std::move(src[built]));
                    else
                        std::construct_at(dst + built, src[built]);
                }
            } catch (...) {
                destroy_range(dst, built);
                throw;
            }
            for (std::size_t i = 0; i < n; ++i)
                std::destroy_at(src + i);
        }
    }
    static T* heap_alloc(std::size_t n) noexcept {
        if (n > SIZE_MAX / sizeof(T)) [[unlikely]]
            overflow_TA(PPTR_RETADDR());
        void* p = alignof(T) > kAlign ? pmalloc::pm_malloc_aligned(n * sizeof(T), alignof(T))
            : pmalloc::pm_malloc(n * sizeof(T));
        if (!p)
            std::abort();
        return static_cast<T*>(p);
    }
    static void heap_dealloc(T* p) noexcept {
        if (alignof(T) > kAlign) pmalloc::pm_free_aligned(p);
        else pmalloc::pm_free(p);
    }
    void heap_free() noexcept {
        if (on_heap())
            heap_dealloc(ptr);
    }
    void back_to_inline() noexcept {
        heap_free();
        ptr = inline_buf();
        m_capacity = InlineCap;
    }

    // ---- ctors / dtor ------------------------------------------------------
    vec_t() noexcept = default;
    ~vec_t() noexcept {
        destroy_range(ptr, m_len);
        heap_free();
        m_gen = ~std::size_t{ 0 };
    }
    vec_t(const vec_t& other) {
        try {
            *this = other;
        } catch (...) {
            destroy_range(ptr, m_len);
            heap_free();
            throw;
        }
    }
    vec_t(vec_t&& other) noexcept(kTrivial || std::is_nothrow_move_constructible_v<T>) {
        *this = std::move(other);
    }
    vec_t(std::initializer_list<T> init) {
        try {
            reserve(init.size());
            for (const T& v : init) {
                std::construct_at(ptr + m_len, v);
                ++m_len;
            }
        } catch (...) {
            destroy_range(ptr, m_len);
            heap_free();
            throw;
        }
    }

    // ---- observers ---------------------------------------------------------
    constexpr std::size_t size() const noexcept { return m_len; }
    constexpr std::size_t capacity() const noexcept { return m_capacity; }
    constexpr bool empty() const noexcept { return m_len == 0; }
    constexpr T* data() noexcept { return ptr; }
    constexpr const T* data() const noexcept { return ptr; }
    constexpr T* begin() noexcept { return ptr; }
    constexpr T* end() noexcept { return ptr + m_len; }
    constexpr const T* begin() const noexcept { return ptr; }
    constexpr const T* end() const noexcept { return ptr + m_len; }

    ref reference(std::size_t i = 0) noexcept {
        if (i >= m_len) [[unlikely]]
            report_oob(i, m_len, PPTR_RETADDR());
        return { this, i, m_gen };
    }
    bool valid(const ref& r) const noexcept {
        return r.v == this && r.gen == m_gen && r.i < m_len;
    }

    [[noreturn]] PPTR_COLD static void report_oob(std::size_t idx, std::size_t len,
        void* ra) noexcept {
        auto s = locate(ra);
        std::fprintf(stderr, "vec_t: OOB detected [ index=%zu, size=%zu, rva=0x%llx ]\n",
            idx, len, s.rva);
        std::fflush(stderr);
        std::abort();
    }
    T& operator[](std::size_t index) noexcept {
        if (index >= m_len) [[unlikely]]
            report_oob(index, m_len, PPTR_RETADDR());
        return ptr[index];
    }
    const T& operator[](std::size_t index) const noexcept {
        if (index >= m_len) [[unlikely]]
            report_oob(index, m_len, PPTR_RETADDR());
        return ptr[index];
    }
    T& back() noexcept { return (*this)[m_len ? m_len - 1 : 0]; }
    T& front() noexcept { return (*this)[0]; }

    // ---- modifiers ---------------------------------------------------------
    void reserve(std::size_t new_cap) {
        if (new_cap > SIZE_MAX / sizeof(T)) [[unlikely]]
            overflow_TA(PPTR_RETADDR());
        if (new_cap <= m_capacity)
            return;
        T* np = heap_alloc(new_cap);
        try {
            relocate(np, ptr, m_len);
        } catch (...) {
            heap_dealloc(np);
            throw;
        }
        heap_free();
        ptr = np;
        m_capacity = new_cap;
        m_gen = next_gen();
    }
    void grow_for_one() {
        if (m_len == m_capacity) [[unlikely]] {
            if (m_capacity > SIZE_MAX / 2) overflow_TA(PPTR_RETADDR());
            reserve(m_capacity * 2);
        }
    }
    template <class... A> T& emplace_back(A &&...args) {
        T tmp(std::forward<A>(args)...); // safe if args alias an element
        grow_for_one();
        T* p = std::construct_at(ptr + m_len, std::move(tmp));
        ++m_len;
        return *p;
    }
    void push(const T& v) { emplace_back(v); }
    void push(T&& v) { emplace_back(std::move(v)); }
    void push_back(const T& v) { emplace_back(v); }
    void push_back(T&& v) { emplace_back(std::move(v)); }
    void pop_back() noexcept {
        if (m_len == 0) [[unlikely]]
            report_oob(0, 0, PPTR_RETADDR());
        std::destroy_at(ptr + --m_len);
        m_gen = next_gen();
    }

    void clear(bool fill_null_memory = 0) noexcept {
        destroy_range(ptr, m_len);
        if constexpr (kTrivial) {
            if (fill_null_memory && m_len > 0)
                std::memset(ptr, 0, m_len * sizeof(T));
        }
        m_len = 0;
        m_gen = next_gen();
    }
    void erase(std::size_t index, std::size_t count)
        noexcept(kTrivial || std::is_nothrow_move_assignable_v<T>) {
        if (index > m_len || count > m_len - index) [[unlikely]]
            report_oob(index + count, m_len, PPTR_RETADDR());
        if (count == 0)
            return;
        const std::size_t tail = m_len - (index + count);
        if constexpr (kTrivial) {
            if (tail) std::memmove(ptr + index, ptr + index + count, tail * sizeof(T));
        }
        else {
            for (std::size_t i = 0; i < tail; ++i)
                ptr[index + i] = std::move(ptr[index + count + i]);
            destroy_range(ptr + (m_len - count), count);
        }
        m_len -= count;
        m_gen = next_gen();
    }
    void reset() noexcept {
        destroy_range(ptr, m_len);
        m_len = 0;
        back_to_inline();
        m_gen = next_gen();
    }

    vec_t& operator=(const vec_t& other) {
        if (this == &other)
            return *this;
        destroy_range(ptr, m_len);
        m_len = 0;
        if (other.m_len <= InlineCap) {
            if (on_heap()) back_to_inline();
        }
        else if (m_capacity < other.m_len) {
            heap_free();
            ptr = heap_alloc(other.m_len);
            m_capacity = other.m_len;
        }
         if constexpr (kTrivial) {
            if (other.m_len)
                std::memcpy(ptr, other.ptr, other.m_len * sizeof(T));
            m_len = other.m_len;
        }
        else {
            for (std::size_t i = 0; i < other.m_len; ++i) {
                std::construct_at(ptr + i, other.ptr[i]);
                m_len = i + 1;
            }
        }
        m_gen = next_gen();
        return *this;
    }
    vec_t& operator=(vec_t&& other)
        noexcept(kTrivial || std::is_nothrow_move_constructible_v<T>) {
        if (this == &other)
            return *this;
        destroy_range(ptr, m_len);
        m_len = 0;
        back_to_inline();
        if (!other.on_heap()) {
            relocate(inline_buf(), other.ptr, other.m_len);
        }
        else {
            ptr = other.ptr;
            m_capacity = other.m_capacity;
            other.ptr = other.inline_buf();
            other.m_capacity = InlineCap;
        }
        m_len = other.m_len;
        other.m_len = 0;
        m_gen = next_gen();
        other.m_gen = next_gen();
        return *this;
    }
};

// concept to std::list 
namespace tl {
    inline constexpr bool isSafeVecUsage = false;

    template <typename T0, typename T1, typename T2> struct l {
        T0 v0;
        T1 v1;
        T2 v2;
        T0 first() {
            return v0;
        }
        T1 two() {
            return v1;
        }
        T2 last() {
            return v2;
        }
    };
    template <typename T0, typename T1, typename T2>
    using list = vec_t<l<T0, T1, T2>>;

}// namespace tl
namespace t {

namespace detail {
template <std::integral T>
constexpr bool checked_add(T a, T b, T &res) noexcept {
#if !defined(PM_CHECKED_FALLBACK) && (defined(__GNUC__) || defined(__clang__))
  return __builtin_add_overflow(a, b, &res);
#else
  if constexpr (std::is_unsigned_v<T>) {
    res = static_cast<T>(a + b);
    return res < a;
  } else {
    constexpr T mx = std::numeric_limits<T>::max();
    constexpr T mn = std::numeric_limits<T>::min();
    if ((b > 0 && a > mx - b) || (b < 0 && a < mn - b))
      return true;
    res = static_cast<T>(a + b);
    return false;
  }
#endif
}

template <std::integral T>
constexpr bool checked_sub(T a, T b, T &res) noexcept {
#if !defined(PM_CHECKED_FALLBACK) && (defined(__GNUC__) || defined(__clang__))
  return __builtin_sub_overflow(a, b, &res);
#else
  if constexpr (std::is_unsigned_v<T>) {
    res = static_cast<T>(a - b);
    return a < b;
  } else {
    constexpr T mx = std::numeric_limits<T>::max();
    constexpr T mn = std::numeric_limits<T>::min();
    if ((b < 0 && a > mx + b) || (b > 0 && a < mn + b))
      return true;
    res = static_cast<T>(a - b);
    return false;
  }
#endif
}

template <std::integral T>
constexpr bool checked_mul(T a, T b, T &res) noexcept {
#if !defined(PM_CHECKED_FALLBACK) && (defined(__GNUC__) || defined(__clang__))
  return __builtin_mul_overflow(a, b, &res);
#else
  if (a == 0 || b == 0) {
    res = 0;
    return false;
  }
  constexpr T mx = std::numeric_limits<T>::max();
  if constexpr (std::is_unsigned_v<T>) {
    if (a > mx / b)
      return true;
  } else {
    constexpr T mn = std::numeric_limits<T>::min();
    if (a > 0) {
      if (b > 0) {
        if (a > mx / b)
          return true;
      } else {
        if (b < mn / a)
          return true;
      }
    } else {
      if (b > 0) {
        if (a < mn / b)
          return true;
      } else {
        if (b < mx / a)
          return true;
      }
    }
  }
  res = static_cast<T>(a * b);
  return false;
#endif
}
} // namespace detail

[[noreturn]] PPTR_COLD inline void overflow_T(void *ra) noexcept {
  overflow_TA(ra);
}

// Строгий safe-тип: смешивать с сырыми числами нельзя, это ошибка компиляции.
//  * конструктор только из точного T и explicit; любой другой тип удалён
//  * операторы принимают type, а не T; operator T() явный
//  * присваивания сырого значения нет
template <typename T> struct type {
  static_assert(std::is_trivially_copyable_v<T>,
                "T must be trivially copyable for atomic_ref");

  alignas(std::atomic_ref<T>::required_alignment) T val{};

  constexpr type() noexcept = default;
  constexpr explicit type(T v) noexcept : val(v) {}
  template <class U>
    requires(!std::same_as<U, T>)
  type(U) = delete;

  constexpr T get() const noexcept { return val; }
  explicit constexpr operator T() const noexcept { return val; }
  auto safe() noexcept { return std::atomic_ref<T>{val}; }

  friend constexpr bool operator==(type, type) noexcept = default;
  friend constexpr auto operator<=>(type, type) noexcept = default;

  type operator-() const noexcept
    requires std::integral<T>
  {
    T res{};
    if (detail::checked_sub(T{0}, val, res)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return type{res};
  }

  type operator+(type rhs) const noexcept
    requires std::integral<T>
  {
    T res{};
    if (detail::checked_add(val, rhs.val, res)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return type{res};
  }
  type operator-(type rhs) const noexcept
    requires std::integral<T>
  {
    T res{};
    if (detail::checked_sub(val, rhs.val, res)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return type{res};
  }
  type operator*(type rhs) const noexcept
    requires std::integral<T>
  {
    T res{};
    if (detail::checked_mul(val, rhs.val, res)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return type{res};
  }
  type operator/(type rhs) const noexcept
    requires std::integral<T>
  {
    if (rhs.val == 0) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    if constexpr (std::is_signed_v<T>) {
      if (val == std::numeric_limits<T>::min() && rhs.val == T{-1}) [[unlikely]]
        overflow_TA(PPTR_RETADDR());
    }
    return type{static_cast<T>(val / rhs.val)};
  }
  type operator%(type rhs) const noexcept
    requires std::integral<T>
  {
    if (rhs.val == 0) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    if constexpr (std::is_signed_v<T>) {
      if (val == std::numeric_limits<T>::min() && rhs.val == T{-1}) [[unlikely]]
        overflow_TA(PPTR_RETADDR());
    }
    return type{static_cast<T>(val % rhs.val)};
  }

  type &operator+=(type rhs) noexcept
    requires std::integral<T>
  {
    if (detail::checked_add(val, rhs.val, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return *this;
  }
  type &operator-=(type rhs) noexcept
    requires std::integral<T>
  {
    if (detail::checked_sub(val, rhs.val, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return *this;
  }
  type &operator*=(type rhs) noexcept
    requires std::integral<T>
  {
    if (detail::checked_mul(val, rhs.val, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return *this;
  }
  type &operator/=(type rhs) noexcept
    requires std::integral<T>
  {
    *this = *this / rhs;
    return *this;
  }
  type &operator%=(type rhs) noexcept
    requires std::integral<T>
  {
    *this = *this % rhs;
    return *this;
  }

  type &operator++() noexcept
    requires std::integral<T>
  {
    if (detail::checked_add(val, T{1}, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return *this;
  }
  type operator++(int) noexcept
    requires std::integral<T>
  {
    type old = *this;
    if (detail::checked_add(val, T{1}, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return old;
  }
  type &operator--() noexcept
    requires std::integral<T>
  {
    if (detail::checked_sub(val, T{1}, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return *this;
  }
  type operator--(int) noexcept
    requires std::integral<T>
  {
    type old = *this;
    if (detail::checked_sub(val, T{1}, val)) [[unlikely]]
      overflow_TA(PPTR_RETADDR());
    return old;
  }

};

} // namespace t
} // namespace ptype
template <typename T> using vec = ptype::vec_t<T>;
template <typename T, size_t size> using arr = ptype::arr_t<T, size>;
template <typename T> using type = ptype::t::type<T>;
template <typename T0, typename T1, typename T2> using lst = ptype::tl::list<T0, T1, T2>;
} // namespace pmalloc
#include <cstdint>
#include <limits>
#include <type_traits>

namespace pmalloc::literals {

namespace detail {
    struct parsed_u64 {
        unsigned long long value;
        bool overflow;
    };

    template <unsigned long long Base, char... Cs>
    constexpr parsed_u64 parse_digits() {
        constexpr unsigned long long umax =
            std::numeric_limits<unsigned long long>::max();
        unsigned long long result = 0;
        bool overflow = false;
        auto add_digit = [&](char c) {
            unsigned long long d = static_cast<unsigned long long>(c - '0');
            if (result > (umax - d) / Base)
                overflow = true;
            else
                result = result * Base + d;
        };
        (add_digit(Cs), ...);
        return {result, overflow};
    }

    template <char... Cs>
    constexpr parsed_u64 parse_decimal() {
        static_assert(((Cs >= '0' && Cs <= '9') && ...),
                      "pmalloc literals support plain decimal digits only "
                      "(no hex/octal/binary, no ' digit separators)");
        return parse_digits<10, Cs...>();
    }

} // namespace detail
template <char... Cs>
constexpr auto operator""_i8() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int8_t>::max()),
                  "literal overflow for type<int8_t>, use a wider suffix");
    return pmalloc::type<int8_t>{static_cast<int8_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u8() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint8_t>::max()),
                  "literal overflow for type<uint8_t>, use a wider suffix");
    return pmalloc::type<uint8_t>{static_cast<uint8_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i16() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int16_t>::max()),
                  "literal overflow for type<int16_t>, use a wider suffix");
    return pmalloc::type<int16_t>{static_cast<int16_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u16() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint16_t>::max()),
                  "literal overflow for type<uint16_t>, use a wider suffix");
    return pmalloc::type<uint16_t>{static_cast<uint16_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i32() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int32_t>::max()),
                  "literal overflow for type<int32_t>, use _i64");
    return pmalloc::type<int32_t>{static_cast<int32_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u32() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint32_t>::max()),
                  "literal overflow for type<uint32_t>, use _u64");
    return pmalloc::type<uint32_t>{static_cast<uint32_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i64() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow: value does not fit in 64 bits");
    constexpr unsigned long long v = p.value;
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int64_t>::max()),
                  "literal overflow for type<int64_t>");
    return pmalloc::type<int64_t>{static_cast<int64_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u64() {
    constexpr auto p = detail::parse_decimal<Cs...>();
    static_assert(!p.overflow, "literal overflow for type<uint64_t>");
    return pmalloc::type<uint64_t>{static_cast<uint64_t>(p.value)};
}
constexpr auto operator""_f32(long double v) noexcept {
    return pmalloc::type<float>{static_cast<float>(v)};
}
constexpr auto operator""_d(long double v) noexcept {
    return pmalloc::type<double>{static_cast<double>(v)};
}
} // namespace pmalloc::literals