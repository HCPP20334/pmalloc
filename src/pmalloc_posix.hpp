// pmalloc - PahomEngine memory Allocator (POSIX / Linux / macOS)
// created: 19:52 , 06.10.26

#pragma once

#include <sys/mman.h>
#include <unistd.h>
#include <sched.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <array>
#include <immintrin.h>
#include <memory>
#include <thread>
#include <array>
#include <type_traits>
#include <concepts>

#include <cstdio>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

#ifdef PM_STATS
#define PM_STAT(x) x
#else
#define PM_STAT(x) ((void)0)
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define PM_NOINLINE __declspec(noinline)
#else
#define PM_NOINLINE __attribute__((noinline))
#endif
#include <dlfcn.h>
namespace pmalloc {

constexpr std::size_t kSegmentSize   = 64 * 1024;
constexpr std::size_t kAlign         = 64;
constexpr std::size_t kSmallMax      = 8 * 1024;
constexpr std::size_t kNumClasses    = kSmallMax / kAlign;
constexpr std::size_t kLargeClass    = kNumClasses;
constexpr std::uint32_t kSegmentMagic = 0x504D5347u;
constexpr std::uint32_t kLargeMagic   = 0x504D4C47u;
constexpr std::size_t kLargeMinBucket = 16 * 1024;
constexpr std::size_t kLargeBuckets   = 45;
constexpr std::size_t kLargePerBucket = 8;
constexpr std::size_t kLargeCacheMax  = 128 * 1024 * 1024;
constexpr std::size_t kLargeHotBudget = 16 * 1024 * 1024;   // не используется (оставлено для совместимости с win)
constexpr std::uint32_t kFlagFresh    = 1u;
constexpr std::uint32_t kFlagHot      = 2u;
constexpr std::size_t kLargeBucketBudget = 4 * 1024 * 1024;   // целевой объём кэша на бакет
constexpr std::size_t kLargePerBucketMax = 512;               // потолок числа блоков на бакет
constexpr std::size_t kSegmentCacheBytes = 16 * 1024 * 1024;  // общий лимит кэша пустых малых сегментов

struct FreeNode {
    FreeNode* next;
};

struct ThreadHeap;

struct Segment {
    std::uint32_t magic;
    std::uint32_t size_class;
    std::uint32_t block_size;
    std::uint32_t reserved;
    FreeNode*     free_list;
    std::atomic<FreeNode*>   remote_free;
    std::atomic<ThreadHeap*> owner;
    std::size_t   used;
    std::size_t   total_bytes;
    Segment*      next;
};

struct ThreadHeap {
    Segment* segments[kNumClasses]{};
    Segment* active[kNumClasses]{};
#ifdef PM_STATS
    std::uint64_t n_alloc  = 0;   
    std::uint64_t n_free   = 0;   
    std::uint64_t n_remote = 0;   
#endif
};

constexpr std::size_t align_up(std::size_t v, std::size_t a) noexcept {
    return (v + a - 1) & ~(a - 1);
}

constexpr std::size_t kHeader = align_up(sizeof(Segment), kAlign);

inline std::atomic<Segment*> g_abandoned{nullptr};

// Выравниваем для предотвращения ложного разделения кэш-линий в многопоточной среде
struct alignas(64) SegmentCacheNode {
    Segment* head;
    std::atomic<std::size_t> count;
    std::atomic<int> lock;
};

inline SegmentCacheNode g_seg_cache[kNumClasses];
inline std::atomic<std::size_t> g_seg_cache_bytes{0};

inline std::size_t page_size() noexcept {
    static const std::size_t ps = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    return ps;
}

inline std::atomic<std::size_t>   g_os_bytes{0};    
inline std::atomic<std::size_t>   g_os_peak{0};    
inline std::atomic<std::uint64_t> g_os_maps{0};      
inline std::atomic<std::uint64_t> g_os_unmaps{0};    
inline std::atomic<std::uint64_t> g_large_allocs{0}; 
inline std::atomic<std::uint64_t> g_large_hits{0};   
inline std::atomic<std::uint64_t> g_dead_alloc{0}, g_dead_free{0}, g_dead_remote{0};

inline void os_free(void* p, std::size_t bytes) noexcept {
    ::munmap(p, bytes);
    g_os_bytes.fetch_sub(bytes, std::memory_order_relaxed);
    g_os_unmaps.fetch_add(1, std::memory_order_relaxed);
}

inline void os_advise_free(void* p, std::size_t bytes) noexcept {
#if defined(MADV_FREE)
    if (::madvise(p, bytes, MADV_FREE) == 0) return;
#endif
    ::madvise(p, bytes, MADV_DONTNEED);
}

inline void* os_alloc_aligned(std::size_t bytes, std::size_t align) noexcept {
    if (bytes > SIZE_MAX - align) return nullptr;
    std::size_t len = bytes + align;
    void* m = ::mmap(nullptr, len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return nullptr;
    char* raw  = static_cast<char*>(m);
    char* base = reinterpret_cast<char*>(
        align_up(reinterpret_cast<std::uintptr_t>(raw), align));
    if (base > raw) ::munmap(raw, static_cast<std::size_t>(base - raw));
    char* tail   = base + bytes;
    char* rawend = raw + len;
    if (rawend > tail) ::munmap(tail, static_cast<std::size_t>(rawend - tail));
    
    std::size_t now = g_os_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
    std::size_t pk  = g_os_peak.load(std::memory_order_relaxed);
    while (now > pk && !g_os_peak.compare_exchange_weak(pk, now, std::memory_order_relaxed)) {
    }
    g_os_maps.fetch_add(1, std::memory_order_relaxed);

    return base;
}

inline std::size_t classify(std::size_t size) noexcept {
    if (size == 0) return 0;
    if (size > kSmallMax) return kLargeClass;
    return (size + kAlign - 1) / kAlign - 1;
}

inline std::size_t block_size_of(std::size_t ci) noexcept {
    return (ci + 1) * kAlign;
}

inline void drain(Segment* s) noexcept {
    FreeNode* r = s->remote_free.exchange(nullptr, std::memory_order_acquire);
    if (!r) return;
    std::size_t n = 1;
    FreeNode* tail = r;
    while (tail->next) {
        tail = tail->next;
        ++n;
    }
    tail->next   = s->free_list;
    s->free_list = r;
    s->used -= n;
}

inline Segment* segment_cache_pop(std::size_t ci) noexcept {
    SegmentCacheNode& sc = g_seg_cache[ci];
    while (sc.lock.exchange(1, std::memory_order_acquire)) {
        sched_yield(); // Уступаем процессор, если блокировка занята
    }
    Segment* s = sc.head;
    if (s) {
        sc.head = s->next;
        sc.count.fetch_sub(1, std::memory_order_relaxed);
        g_seg_cache_bytes.fetch_sub(kSegmentSize, std::memory_order_relaxed);
    }
    sc.lock.store(0, std::memory_order_release);
    return s;
}

inline void segment_cache_push(Segment* s, std::size_t ci) noexcept {
    if (g_seg_cache_bytes.fetch_add(kSegmentSize, std::memory_order_relaxed) + kSegmentSize
        > kSegmentCacheBytes) {
        g_seg_cache_bytes.fetch_sub(kSegmentSize, std::memory_order_relaxed);
        os_free(s, kSegmentSize);
        return;
    }
    SegmentCacheNode& sc = g_seg_cache[ci];
    while (sc.lock.exchange(1, std::memory_order_acquire)) {
        sched_yield();
    }
    s->next = sc.head;
    sc.head = s;
    sc.count.fetch_add(1, std::memory_order_relaxed);
    sc.lock.store(0, std::memory_order_release);
}

/// Возвращает ОС все сегменты из кэша пустых малых сегментов.
inline void pm_segment_cache_release() noexcept {
    for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
        SegmentCacheNode& sc = g_seg_cache[ci];
        while (sc.lock.exchange(1, std::memory_order_acquire)) {
            sched_yield();
        }
        Segment* list = sc.head;
        sc.head = nullptr;
        sc.count.store(0, std::memory_order_relaxed);
        sc.lock.store(0, std::memory_order_release);
        while (list) {
            Segment* next = list->next;
            g_seg_cache_bytes.fetch_sub(kSegmentSize, std::memory_order_relaxed);
            os_free(list, kSegmentSize);
            list = next;
        }
    }
}

inline void heap_release(ThreadHeap& h) noexcept {
#ifdef PM_STATS
    g_dead_alloc.fetch_add(h.n_alloc, std::memory_order_relaxed);
    g_dead_free.fetch_add(h.n_free, std::memory_order_relaxed);
    g_dead_remote.fetch_add(h.n_remote, std::memory_order_relaxed);
    h.n_alloc = h.n_free = h.n_remote = 0;
#endif
    for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
        Segment* s = h.segments[ci];
        while (s) {
            Segment* next = s->next;
            drain(s);
            if (s->used == 0) {
                segment_cache_push(s, ci);
            } else {
                s->owner.store(nullptr, std::memory_order_release);
                Segment* head = g_abandoned.load(std::memory_order_relaxed);
                do {
                    s->next = head;
                } while (!g_abandoned.compare_exchange_weak(
                    head, s, std::memory_order_release, std::memory_order_relaxed));
            }
            s = next;
        }
        h.segments[ci] = nullptr;
        h.active[ci]   = nullptr;
    }
}

struct TlsHeap {
    ThreadHeap heap{};
    ~TlsHeap() noexcept { heap_release(heap); }
};

inline ThreadHeap& tls_heap() noexcept {
    thread_local TlsHeap t;
    return t.heap;
}

PM_NOINLINE inline Segment* segment_new(ThreadHeap& h, std::size_t ci) noexcept {
    Segment* seg = segment_cache_pop(ci);
    if (seg) {
        // Оптимизация: сегмент уже содержит готовый free_list, так как он попадает 
        // в кэш только при used == 0. Не нужно пересобирать список в O(N).
        seg->owner.store(&h, std::memory_order_relaxed);
        seg->next      = h.segments[ci];
        h.segments[ci] = seg;
        return seg;
    }

    std::size_t bs = block_size_of(ci);
    if (kHeader + bs > kSegmentSize) return nullptr;

    void* raw = os_alloc_aligned(kSegmentSize, kSegmentSize);
    if (!raw) return nullptr;

    seg = new (raw) Segment{};
    seg->magic       = kSegmentMagic;
    seg->size_class  = static_cast<std::uint32_t>(ci);
    seg->block_size  = static_cast<std::uint32_t>(bs);
    seg->reserved    = static_cast<std::uint32_t>(((1ull << 32) + bs - 1) / bs); // ceil(2^32/bs)
    seg->free_list   = nullptr;
    seg->used        = 0;
    seg->total_bytes = kSegmentSize;
    seg->owner.store(&h, std::memory_order_relaxed);

    std::size_t count = (kSegmentSize - kHeader) / bs;
    char* start = static_cast<char*>(raw) + kHeader;
    for (std::size_t k = count; k-- > 0;) {
        auto* node = reinterpret_cast<FreeNode*>(start + k * bs);
        node->next = seg->free_list;
        seg->free_list = node;
    }

    seg->next      = h.segments[ci];
    h.segments[ci] = seg;
    return seg;
}

PM_NOINLINE inline void adopt_abandoned(ThreadHeap& h) noexcept {
    Segment* list = g_abandoned.exchange(nullptr, std::memory_order_acquire);
    while (list) {
        Segment* next = list->next;
        list->owner.store(&h, std::memory_order_release);
        drain(list);
        std::size_t ci = list->size_class;
        if (list->used == 0) {
            segment_cache_push(list, ci);
        } else {
            list->next     = h.segments[ci];
            h.segments[ci] = list;
        }
        list = next;
    }
}

inline Segment* find_segment(ThreadHeap& h, std::size_t ci) noexcept {
    for (Segment* s = h.segments[ci]; s; s = s->next) {
        if (!s->free_list) drain(s);
        if (s->free_list) return s;
    }
    return nullptr;
}

PM_NOINLINE inline Segment* refill(ThreadHeap& h, std::size_t ci) noexcept {
    Segment* s = find_segment(h, ci);
    if (!s) {
        adopt_abandoned(h);
        s = find_segment(h, ci);
    }
    if (!s) s = segment_new(h, ci);
    if (s) h.active[ci] = s;
    return s;
}

inline Segment* segment_of(const void* p) noexcept {
    std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(p);
    std::uintptr_t base = addr & ~(static_cast<std::uintptr_t>(kSegmentSize) - 1);
    auto* seg = reinterpret_cast<Segment*>(base);
    if (seg->magic != kSegmentMagic && seg->magic != kLargeMagic) return nullptr;
    return seg;
}

inline char* block_start(Segment* seg, void* p) noexcept {
    char* first = reinterpret_cast<char*>(seg) + kHeader;
    std::size_t off = static_cast<std::size_t>(static_cast<char*>(p) - first);
    // off < 64K, bs <= 8K: (off * ceil(2^32/bs)) >> 32 == off / bs  (точно)
    std::size_t idx = static_cast<std::size_t>((static_cast<std::uint64_t>(off) * seg->reserved) >> 32);
    return first + idx * seg->block_size;
}

// Выравниваем кэш больших бакетов
struct alignas(64) LargeBucket {
    std::atomic<int> lock{0};
    Segment*         head  = nullptr;
    std::size_t      count = 0;
};

inline LargeBucket g_large[kLargeBuckets];
inline std::atomic<std::size_t> g_large_bytes{0};
inline std::atomic<std::size_t> g_large_hot{0};

inline void bucket_lock(LargeBucket& b) noexcept {
    while (b.lock.exchange(1, std::memory_order_acquire)) {
        sched_yield();
    }
}

inline std::size_t bucket_cap(std::size_t total) noexcept {
    std::size_t c = kLargeBucketBudget / total;
    return c < kLargePerBucket ? kLargePerBucket
                               : (c > kLargePerBucketMax ? kLargePerBucketMax : c);
}

inline void bucket_unlock(LargeBucket& b) noexcept {
    b.lock.store(0, std::memory_order_release);
}

inline std::size_t large_round(std::size_t n, std::size_t& idx) noexcept {
    if (n <= kLargeMinBucket) {
        idx = 0;
        return kLargeMinBucket;
    }
    std::size_t m = 0;
    for (std::size_t x = n - 1; x >>= 1;) ++m;
    if (m > 24) {
        idx = kLargeBuckets;
        return n;
    }
    std::size_t step = std::size_t(1) << (m - 2);
    std::size_t k    = (n + step - 1) / step;
    idx = 1 + (m - 14) * 4 + (k - 5);
    return k * step;
}

inline Segment* large_pop(std::size_t idx) noexcept {
    LargeBucket& b = g_large[idx];
    bucket_lock(b);
    Segment* s = b.head;
    if (s) {
        b.head = s->next;
        b.count--;
        g_large_bytes.fetch_sub(s->total_bytes, std::memory_order_relaxed);
        if (s->reserved & kFlagHot)
            g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
    }
    bucket_unlock(b);
    if (s) {
        s->next     = nullptr;
        s->reserved = 0;
    }
    return s;
}

inline void large_release(Segment* seg) noexcept {
    std::size_t idx   = seg->block_size;
    std::size_t total = seg->total_bytes;
    if (idx >= kLargeBuckets ||
        g_large_bytes.load(std::memory_order_relaxed) + total > kLargeCacheMax) {
        os_free(seg, total);
        return;
    }

    LargeBucket& b = g_large[idx];
    bucket_lock(b);
    if (b.count >= bucket_cap(total)) {
        bucket_unlock(b);
        os_free(seg, total);
        return;
    }
    seg->reserved = kFlagHot;
    seg->next     = b.head;
    b.head        = seg;
    b.count++;
    g_large_bytes.fetch_add(total, std::memory_order_relaxed);
    g_large_hot.fetch_add(total, std::memory_order_relaxed);
    bucket_unlock(b);
}

inline void pm_large_trim() noexcept {
    std::size_t ps = page_size();
    for (std::size_t i = 0; i < kLargeBuckets; ++i) {
        LargeBucket& b = g_large[i];
        bucket_lock(b);
        for (Segment* s = b.head; s; s = s->next) {
            if (s->reserved & kFlagHot) {
                if (s->total_bytes > ps)
                    os_advise_free(reinterpret_cast<char*>(s) + ps, s->total_bytes - ps);
                s->reserved &= ~kFlagHot;
                g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
            }
        }
        bucket_unlock(b);
    }
}

inline void pm_large_release() noexcept {
    for (std::size_t i = 0; i < kLargeBuckets; ++i) {
        LargeBucket& b = g_large[i];
        bucket_lock(b);
        Segment* list = b.head;
        b.head  = nullptr;
        b.count = 0;
        for (Segment* s = list; s; s = s->next) {
            g_large_bytes.fetch_sub(s->total_bytes, std::memory_order_relaxed);
            if (s->reserved & kFlagHot)
                g_large_hot.fetch_sub(s->total_bytes, std::memory_order_relaxed);
        }
        bucket_unlock(b);
        while (list) {
            Segment* next = list->next;
            os_free(list, list->total_bytes);
            list = next;
        }
    }
}

PM_NOINLINE inline void* large_alloc(std::size_t size, std::size_t alignment) noexcept {
    std::size_t offset = align_up(kHeader, alignment);
    if (offset >= kSegmentSize) return nullptr;
    std::size_t ps = page_size();
    if (size > SIZE_MAX - offset - ps) return nullptr;

    std::size_t idx;
    std::size_t total = align_up(large_round(offset + size, idx), ps);

    g_large_allocs.fetch_add(1, std::memory_order_relaxed);
    if (idx < kLargeBuckets) {
        Segment* c = large_pop(idx);
        if (c) {
            g_large_hits.fetch_add(1, std::memory_order_relaxed);
            return reinterpret_cast<char*>(c) + offset;
        }
    }

    void* raw = os_alloc_aligned(total, kSegmentSize);
    if (!raw) return nullptr;

    auto* seg = new (raw) Segment{};
    seg->magic       = kLargeMagic;
    seg->size_class  = static_cast<std::uint32_t>(kLargeClass);
    seg->block_size  = static_cast<std::uint32_t>(idx);
    seg->reserved    = kFlagFresh;
    seg->total_bytes = total;
    return static_cast<char*>(raw) + offset;
}

inline void* pm_malloc(std::size_t size) noexcept {
    if (size == 0) size = 1;
    if (size > kSmallMax) return large_alloc(size, kAlign);

    std::size_t ci = classify(size);
    ThreadHeap& h  = tls_heap();

    Segment* seg = h.active[ci];
    if (!seg || !seg->free_list) {
        seg = refill(h, ci);
        if (!seg) return nullptr;
    }

    FreeNode* node = seg->free_list;
    seg->free_list = node->next;
    seg->used++;
    PM_STAT(h.n_alloc++);
    return node;
}

inline std::size_t pm_usable_size(void* p) noexcept {
    if (!p) return 0;
    Segment* seg = segment_of(p);
    if (!seg) return 0;
    char* end;
    if (seg->magic == kLargeMagic) {
        end = reinterpret_cast<char*>(seg) + seg->total_bytes;
    } else {
        end = block_start(seg, p) + seg->block_size;
    }
    return static_cast<std::size_t>(end - static_cast<char*>(p));
}

PM_NOINLINE inline void free_large_cold(Segment* seg) noexcept { large_release(seg); }

PM_NOINLINE inline void free_remote_cold(Segment* seg, FreeNode* node) noexcept {
    PM_STAT(tls_heap().n_remote++);
    FreeNode* head = seg->remote_free.load(std::memory_order_relaxed);
    do {
        node->next = head;
    } while (!seg->remote_free.compare_exchange_weak(
        head, node, std::memory_order_release, std::memory_order_relaxed));
}

inline void pm_free(void* p) noexcept {
    if (!p) return;

    Segment* seg = segment_of(p);
    if (!seg) return;

    if (seg->magic == kLargeMagic) [[unlikely]] {
        free_large_cold(seg);
        return;
    }

    auto* node = reinterpret_cast<FreeNode*>(block_start(seg, p));
    ThreadHeap& h = tls_heap();

    if (seg->owner.load(std::memory_order_acquire) == &h) [[likely]] {
        node->next     = seg->free_list;
        seg->free_list = node;
        seg->used--;
        PM_STAT(h.n_free++);
    } else {
        free_remote_cold(seg, node);
    }
}

inline void* pm_calloc(std::size_t n, std::size_t size) noexcept {
    if (size != 0 && n > SIZE_MAX / size) return nullptr;
    std::size_t total = n * size;
    void* p = pm_malloc(total);
    if (!p) return nullptr;
    Segment* seg = segment_of(p);
    if (seg && seg->magic == kLargeMagic && (seg->reserved & kFlagFresh)) return p;
    std::memset(p, 0, total);
    return p;
}

inline void* pm_realloc(void* p, std::size_t new_size) noexcept {
    if (!p) return pm_malloc(new_size);
    if (new_size == 0) { pm_free(p); return nullptr; }

    std::size_t old_size = pm_usable_size(p);
    if (new_size <= old_size) {
        if (new_size >= old_size / 2) return p;
        Segment* seg = segment_of(p);
        if (seg && seg->magic == kSegmentMagic && classify(new_size) == seg->size_class)
            return p;
    }

    void* np = pm_malloc(new_size);
    if (!np) return nullptr;
    std::size_t copy = old_size < new_size ? old_size : new_size;
    std::memcpy(np, p, copy);
    pm_free(p);
    return np;
}

inline void* pm_malloc_aligned(std::size_t size, std::size_t alignment) noexcept {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) return nullptr;   // только степень двойки
    if (alignment <= kAlign) return pm_malloc(size);
    if (size == 0) size = 1;
    if (size > SIZE_MAX - alignment) return nullptr;

    std::size_t total = size + alignment;
    if (total <= kSmallMax) {
        void* raw = pm_malloc(total);
        if (!raw) return nullptr;
        std::uintptr_t aligned = align_up(reinterpret_cast<std::uintptr_t>(raw), alignment);
        return reinterpret_cast<void*>(aligned);
    }
    return large_alloc(size, alignment);
}

inline void pm_free_aligned(void* p) noexcept {
    pm_free(p);
}

inline void pm_collect() noexcept {
    ThreadHeap& h = tls_heap();
    for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
        Segment* prev = nullptr;
        Segment* cur  = h.segments[ci];
        while (cur) {
            Segment* next = cur->next;
            drain(cur);
            if (cur->used == 0) {
                if (prev) prev->next = next;
                else      h.segments[ci] = next;
                if (h.active[ci] == cur) h.active[ci] = nullptr;
                os_free(cur, kSegmentSize);
            } else {
                prev = cur;
            }
            cur = next;
        }
    }
    pm_segment_cache_release();
    pm_large_trim();
}

struct Stats {
    std::size_t   os_bytes;          
    std::size_t   os_peak_bytes;      
    std::size_t   large_cache_bytes;   
    std::size_t   large_cache_hot;    
    std::uint64_t os_maps;            
    std::uint64_t os_unmaps;          
    std::uint64_t large_allocs;       
    std::uint64_t large_cache_hits;   
    std::uint64_t exited_allocs;
    std::uint64_t exited_frees;
    std::uint64_t exited_remote_frees;
};

inline Stats pm_stats() noexcept {
    Stats s{};
    s.os_bytes            = g_os_bytes.load(std::memory_order_relaxed);
    s.os_peak_bytes       = g_os_peak.load(std::memory_order_relaxed);
    s.large_cache_bytes   = g_large_bytes.load(std::memory_order_relaxed);
    s.large_cache_hot     = g_large_hot.load(std::memory_order_relaxed);
    s.os_maps             = g_os_maps.load(std::memory_order_relaxed);
    s.os_unmaps           = g_os_unmaps.load(std::memory_order_relaxed);
    s.large_allocs        = g_large_allocs.load(std::memory_order_relaxed);
    s.large_cache_hits    = g_large_hits.load(std::memory_order_relaxed);
    s.exited_allocs       = g_dead_alloc.load(std::memory_order_relaxed);
    s.exited_frees        = g_dead_free.load(std::memory_order_relaxed);
    s.exited_remote_frees = g_dead_remote.load(std::memory_order_relaxed);
    return s;
}

struct ThreadStats {
    std::size_t   segments;        
    std::size_t   reserved_bytes;  
    std::size_t   live_blocks;     
    std::size_t   live_bytes;      
    double        utilization;     
    std::uint64_t allocs;          
    std::uint64_t frees;           
    std::uint64_t remote_frees;    
};

inline ThreadStats pm_thread_stats() noexcept {
    ThreadStats t{};
    ThreadHeap& h = tls_heap();
    for (std::size_t ci = 0; ci < kNumClasses; ++ci) {
        for (Segment* s = h.segments[ci]; s; s = s->next) {
            drain(s);
            ++t.segments;
            t.live_blocks += s->used;
            t.live_bytes  += s->used * s->block_size;
        }
    }
    t.reserved_bytes = t.segments * kSegmentSize;
    t.utilization    = t.reserved_bytes ? double(t.live_bytes) / double(t.reserved_bytes) : 0.0;
#ifdef PM_STATS
    t.allocs = h.n_alloc;
    t.frees  = h.n_free;
    t.remote_frees = h.n_remote;
#endif
    return t;
}

template <typename T>
struct pmallocator_cpp {
    using value_type = T;

    pmallocator_cpp() noexcept = default;
    template <typename U>
    pmallocator_cpp(const pmallocator_cpp<U>&) noexcept {}

    T* allocate(std::size_t n) {
        if (n > SIZE_MAX / sizeof(T)) throw std::bad_alloc();
        void* p = alignof(T) > kAlign
            ? pm_malloc_aligned(n * sizeof(T), alignof(T))
            : pm_malloc(n * sizeof(T));
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }

    void deallocate(T* p, std::size_t) noexcept {
        pm_free(p);
    }

    template <typename U>
    bool operator==(const pmallocator_cpp<U>&) const noexcept { return true; }
    template <typename U>
    bool operator!=(const pmallocator_cpp<U>&) const noexcept { return false; }
};
template <typename T, typename... Args>
[[nodiscard("Warn! ptr no returning!!")]] T *pm_new(Args &&...args) {
  void *raw = pm_malloc(sizeof(T)); // allocate raw memory
  if (!raw)
    return nullptr; // return nullptr if allocation failed

  return new (raw) T(
      std::forward<Args>(args)...); // placement new: construct object in-place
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
inline thread_local uint32_t tls_thread_id = get_thread_id();
inline uint64_t set_id() {
  return (uint64_t(tls_thread_id) << 32) | uint32_t(++tls_local_id);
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

inline thread_local tls_cache tls_free;

inline uint32_t alloc_slot() {
  if (tls_free.count > 0) {
    return tls_free.slots[--tls_free.count];
  }
  return ps.pop_slot();
}

inline void free_slot(uint32_t idx) {
  if (tls_free.count < tls_cache::cap) {
    tls_free.slots[tls_free.count++] = idx;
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

inline thread_local tls_garbage tls_garb;

inline void flush_garbage() { tls_garb.flush(); }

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
  void *mem = malloc_mem(alloc_size);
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
  *static_cast<void **>(mem) = tls_garb.head;
  tls_garb.head = mem;

  if (++tls_garb.count >= 512) {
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

// Replacement for ptype::vec_t: .
template <typename T, std::size_t InlineCap = 32> struct alignas(64) vec_t {
    std::size_t m_gen = 0;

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
    // move n elements into raw dst and destroy the sources
    static void relocate(T* dst, T* src, std::size_t n) noexcept {
        if constexpr (kTrivial) {
            if (n)
                std::memcpy(dst, src, n * sizeof(T));
        }
        else {
            for (std::size_t i = 0; i < n; ++i) {
                std::construct_at(dst + i, std::move(src[i]));
                std::destroy_at(src + i);
            }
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
    void heap_free() noexcept {
        if (on_heap()) {
            if (alignof(T) > kAlign) pmalloc::pm_free_aligned(ptr);
            else pmalloc::pm_free(ptr);
        }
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
    vec_t(const vec_t& other) { *this = other; }
    vec_t(vec_t&& other) noexcept { *this = std::move(other); }
    vec_t(std::initializer_list<T> init) {
        reserve(init.size());
        for (const T& v : init)
            std::construct_at(ptr + m_len++, v);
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

    ref reference(std::size_t i = 0) noexcept { return { this, i, m_gen }; }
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
    void reserve(std::size_t new_cap) noexcept {
        if (new_cap > SIZE_MAX / sizeof(T)) [[unlikely]]
            overflow_TA(PPTR_RETADDR());
        if (new_cap <= m_capacity)
            return;
        T* np = heap_alloc(new_cap);
        relocate(np, ptr, m_len);
        heap_free();
        ptr = np;
        m_capacity = new_cap;
        m_gen++;
    }
    void grow_for_one() noexcept {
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
    }

    void clear(bool fill_null_memory = 0) noexcept {
        destroy_range(ptr, m_len);
        if constexpr (kTrivial) {
            if (fill_null_memory && m_len > 0)
                std::memset(ptr, 0, m_len * sizeof(T));
        }
        m_len = 0;
        m_gen++;
    }
    void erase(std::size_t index, std::size_t count) noexcept {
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
        ++m_gen;
    }
    void reset() noexcept {
        destroy_range(ptr, m_len);
        m_len = 0;
        back_to_inline();
        m_gen++;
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
            // быстрый путь: тривиально копируемый T -> один memcpy (векторизуется, без записи m_len на каждом шаге)
            if (other.m_len)
                std::memcpy(ptr, other.ptr, other.m_len * sizeof(T));
            m_len = other.m_len;
        }
        else {
            for (std::size_t i = 0; i < other.m_len; ++i) {
                std::construct_at(ptr + i, other.ptr[i]);
                m_len = i + 1; // при исключении в конструкторе T остаётся валидное m_len
            }
        }
        m_gen++;
        return *this;
    }
    vec_t& operator=(vec_t&& other) noexcept {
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
        m_gen++;
        other.m_gen++;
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
#if defined(__GNUC__) || defined(__clang__)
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
#if defined(__GNUC__) || defined(__clang__)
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
#if defined(__GNUC__) || defined(__clang__)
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
    template <unsigned long long Base, char... Cs>
    constexpr unsigned long long parse_digits() {
        unsigned long long result = 0;
        ((result = result * Base + static_cast<unsigned long long>(Cs - '0')), ...);
        return result;
    }

    template <char... Cs>
    constexpr unsigned long long parse_decimal() {
        static_assert(((Cs >= '0' && Cs <= '9') && ...),
                      "pmalloc literals support plain decimal digits only "
                      "(no hex/octal/binary, no ' digit separators)");
        return parse_digits<10, Cs...>();
    }

} // namespace detail
template <char... Cs>
constexpr auto operator""_i8() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int8_t>::max()),
                  "literal overflow for type<int8_t>, use a wider suffix");
    return pmalloc::type<int8_t>{static_cast<int8_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u8() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint8_t>::max()),
                  "literal overflow for type<uint8_t>, use a wider suffix");
    return pmalloc::type<uint8_t>{static_cast<uint8_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i16() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int16_t>::max()),
                  "literal overflow for type<int16_t>, use a wider suffix");
    return pmalloc::type<int16_t>{static_cast<int16_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u16() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint16_t>::max()),
                  "literal overflow for type<uint16_t>, use a wider suffix");
    return pmalloc::type<uint16_t>{static_cast<uint16_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i32() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int32_t>::max()),
                  "literal overflow for type<int32_t>, use _i64");
    return pmalloc::type<int32_t>{static_cast<int32_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u32() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<uint32_t>::max()),
                  "literal overflow for type<uint32_t>, use _u64");
    return pmalloc::type<uint32_t>{static_cast<uint32_t>(v)};
}

template <char... Cs>
constexpr auto operator""_i64() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    static_assert(v <= static_cast<unsigned long long>(std::numeric_limits<int64_t>::max()),
                  "literal overflow for type<int64_t>");
    return pmalloc::type<int64_t>{static_cast<int64_t>(v)};
}

template <char... Cs>
constexpr auto operator""_u64() {
    constexpr unsigned long long v = detail::parse_decimal<Cs...>();
    return pmalloc::type<uint64_t>{static_cast<uint64_t>(v)};
}
constexpr auto operator""_f32(long double v) noexcept {
    return pmalloc::type<float>{static_cast<float>(v)};
}
constexpr auto operator""_d(long double v) noexcept {
    return pmalloc::type<double>{static_cast<double>(v)};
}
} // namespace pmalloc::literals