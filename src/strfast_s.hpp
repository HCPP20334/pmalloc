#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

#ifndef STR_PMALLOC_HEADER
#ifdef _WIN32
#define STR_PMALLOC_HEADER "pmalloc_win.hpp"
#else
#define STR_PMALLOC_HEADER "pmalloc_posix.hpp"
#endif
#endif
#include STR_PMALLOC_HEADER

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#ifndef STR_SSO_CAP
#if defined(SSO_LOW)
#define STR_SSO_CAP 32
#else
#define STR_SSO_CAP 128
#endif
#endif

/*
strfast_s.hpp - safe (checked) variant of strfast.hpp.

Drop-in replacement for strfast.hpp: same str::string / str::string_fast,
str::pos, str::ct, colors, indexStr() and mark().

Storage layout:
  * Inline (SSO) buffer: pmalloc::arr<char, STR_SSO_CAP>, capacity
    sso_buffer = STR_SSO_CAP - 1 characters plus the trailing '\0'.
  * Heap buffer: a pptr-managed block struct {
        pmalloc::arr<char, B> data;
    } whose bytes live in a size-class bucket B (see bucket_sizes below).
    The string holds pmalloc::pptr::handle<char> pointing at the block's data
    start (the block has a single member at offset 0). Public raw access
    (get/c_str/data/operator[]/indexStr) validates the slot via handle.get();
    internal mutators use a cached data pointer kept in sync with the inline
    buffer / own handle, and pmalloc::pptr::del(handle) releases the block on
    reallocation/destruction.
  * Size classes: 192, 384, 576, 1088, 2048 (all in pmalloc's small size
    range), then 4160, 8384, ... (B(k+1) = 2*B(k) + 64 from 2048 onward),
    24 buckets total; the largest bucket holds 1,107,296,191 characters. A
    string that needs
    more aborts with a diagnostic. Growth always picks the smallest fitting
    bucket (roughly doubling), so repeated append()/operator+= stay amortized
    O(1).
  * Heap strings are contiguous: get(), c_str(), data(), indexStr() SIMD
    scans and bulk copies all work on one buffer without chunk walking.

What it uses from pmalloc's safe API:
  * pmalloc::arr<char, B> for the inline buffer, every heap block and the
    temporary color buffers.
  * pmalloc::pptr::handle<char> + pmalloc::pptr::ptr<T>() +
    pmalloc::pptr::del() for every heap block.
  * pmalloc::type<size_t> for checked length / capacity arithmetic.
  * operator new/delete for string objects go through pm_malloc_aligned /
    pm_free, since the inline arr is alignas(64).

Bounds and contract checks:
  * operator[] is bounds-checked: i >= size() aborts with a diagnostic.
  * Internal copies, SIMD scans and memcmp ranges are bounded by size() and
    checked lengths.
  * null source with non-zero length, source ranges outside the string (also
    pointers into the storage allocation past size()), and size/capacity
    overflow abort instead of causing UB.
  * Raw pointers returned by get(), c_str() and data() follow ordinary C++
    rules, as with the rest of pmalloc's safe API.

Limits and differences from strfast.hpp:
  * At most pmalloc::pptr::max_ptrs (4096) live heap strings per process;
    allocation beyond that (or OOM in pptr::ptr) aborts with a diagnostic.
  * Heap block memory freed by pptr::del goes to pptr's TLS garbage list and
    is returned to pmalloc when the list fills (512 entries) or on
    collect()/pptr::flush_garbage(). Blocks larger than 2KB are additionally
    flushed right after del so pmalloc's large cache can reuse them at once.
  * Each heap block is an arr<char, B> that is zero-initialized on creation;
    capacity() is the bucket capacity B - 1, not pm_usable_size.
  * Allocator failures abort instead of throwing std::bad_alloc (operator new
    for string objects still throws bad_alloc).
  * Do not include strfast.hpp and strfast_s.hpp in the same translation unit:
    both define str::string.
*/

namespace str {

struct pos {
  int64_t _f, _e;
  pos() : _f(0), _e(0) {}
  pos(int64_t f, int64_t e) : _f(f), _e(e) {}
  int64_t get(int i) const { return i == 0 ? _f : _e; }
};

struct ct {
  uint8_t r, g, b;
  ct() : r(0), g(0), b(0) {}
  ct(uint8_t _r, uint8_t _g, uint8_t _b) : r(_r), g(_g), b(_b) {}
};

inline bool is_colored_buffer = false;

inline bool checkVT100() {
#ifdef _WIN32
  static const bool ok = [] {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode))
      return false;
    return SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
  }();
  return ok;
#else
  return true;
#endif
}

namespace detail {

using color_buf = pmalloc::arr<char, 64>;
// Longest format_color() output: 26-byte prefix + "rrr;ggg;bbbm" (up to 12).
inline constexpr size_t color_max_len = 26 + 12;
static_assert(color_max_len + 5 <= color_buf::size(),
              "color buffer too small for mark()");

[[noreturn]] PPTR_COLD inline void fail(const char *msg) noexcept {
  std::fprintf(stderr, "strfast_s: %s\n", msg);
  std::fflush(stderr);
  std::abort();
}

[[noreturn]] PPTR_COLD inline void report_oob(size_t idx, size_t len) noexcept {
  std::fprintf(stderr, "strfast_s: OOB detected [ index=%zu, size=%zu ]\n", idx,
               len);
  std::fflush(stderr);
  std::abort();
}

inline void check_source(const char *s, size_t n) noexcept {
  if (n != 0 && s == nullptr)
    fail("null source pointer with non-zero length");
}

inline size_t checked_add(size_t a, size_t b) noexcept {
  return (pmalloc::type<size_t>(a) + pmalloc::type<size_t>(b)).get();
}

inline size_t checked_mul(size_t a, size_t b) noexcept {
  return (pmalloc::type<size_t>(a) * pmalloc::type<size_t>(b)).get();
}

inline uint32_t ctz(uint32_t mask) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
  unsigned long index;
  _BitScanForward(&index, mask);
  return static_cast<uint32_t>(index);
#else
  return static_cast<uint32_t>(__builtin_ctz(mask));
#endif
}

inline size_t write_u8(color_buf &out, size_t pos, uint8_t v) noexcept {
  if (v >= 100) {
    out[pos++] = static_cast<char>('0' + v / 100);
    v %= 100;
    out[pos++] = static_cast<char>('0' + v / 10);
    out[pos++] = static_cast<char>('0' + v % 10);
  } else if (v >= 10) {
    out[pos++] = static_cast<char>('0' + v / 10);
    out[pos++] = static_cast<char>('0' + v % 10);
  } else {
    out[pos++] = static_cast<char>('0' + v);
  }
  return pos;
}

inline size_t format_color(color_buf &out, ct c) noexcept {
  static constexpr char prefix[] = "\x1b[38;2;255;255;255m\x1b[48;2;";
  constexpr size_t plen = sizeof(prefix) - 1;
  static_assert(plen + 12 <= color_buf::size(), "color buffer too small");
  std::memcpy(out.data(), prefix, plen);
  size_t pos = plen;
  pos = write_u8(out, pos, c.r);
  out[pos++] = ';';
  pos = write_u8(out, pos, c.g);
  out[pos++] = ';';
  pos = write_u8(out, pos, c.b);
  out[pos++] = 'm';
  return pos;
}

template <size_t N>
inline size_t buf_append(pmalloc::arr<char, N> &dst, size_t pos,
                         const char *src, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    dst[pos] = src[i];
    ++pos;
  }
  return pos;
}

// ---- heap blocks managed by pptr -----------------------------------------
// One block per string, sized from a geometric bucket table. The block has
// a single arr member at offset 0, so the block address is the char* data
// address; string owns it through pmalloc::pptr::handle<char>.

inline constexpr size_t bucket_count = 24;
// Blocks up to small_block_max stay in pmalloc small size classes (one TLS
// bump allocation); larger blocks use pmalloc's large cache. Keeping the
// <= 2KB buckets in the small range avoids 16KB large blocks for short strings.
inline constexpr size_t small_block_max = 2048;

constexpr std::array<size_t, bucket_count> make_bucket_sizes() noexcept {
  return {192,       384,       576,       1088,       2048,
          4160,      8384,      16832,     33728,      67520,
          135104,    270272,    540608,    1081280,    2162624,
          4325312,   8650688,   17301440,  34602944,   69205952,
          138411968, 276824000, 553648064, 1107296192};
}

inline constexpr std::array<size_t, bucket_count> bucket_sizes =
    make_bucket_sizes();
static_assert(bucket_sizes[0] > STR_SSO_CAP,
              "smallest heap bucket must exceed the inline buffer");
static_assert(bucket_sizes[4] == small_block_max,
              "small_block_max must match the bucket table");
static_assert(bucket_sizes[bucket_count - 1] <= size_t{1} << 31,
              "largest heap bucket must fit signed 32-bit sizes");

template <size_t B> struct string_block {
  pmalloc::arr<char, B> data;
};

using string_handle = pmalloc::pptr::handle<char>;

template <size_t B> string_handle alloc_block() {
  static_assert(sizeof(string_block<B>) == B &&
                    alignof(string_block<B>) == 64,
                "unexpected heap block layout");
  static_assert(offsetof(string_block<B>, data) == 0,
                "heap block data must start at offset 0");
  static_assert(std::is_trivially_destructible_v<string_block<B>>,
                "heap blocks are freed as raw char handles");
  auto hb = pmalloc::pptr::ptr<string_block<B>>();
  if (!hb) [[unlikely]]
    fail("pptr allocation failed (out of memory or 4096 live handle limit)");
  string_handle h;
  h.p = reinterpret_cast<char *>(hb.p);
  h.idx = hb.idx;
  h.id = hb.id;
  return h;
}

inline string_handle alloc_block_by_tag(uint8_t tag) {
  switch (tag) {
#define STR_BUCKET_CASE(k)                                                     \
  case k:                                                                      \
    return alloc_block<bucket_sizes[k - 1]>();
    STR_BUCKET_CASE(1)
    STR_BUCKET_CASE(2)
    STR_BUCKET_CASE(3)
    STR_BUCKET_CASE(4)
    STR_BUCKET_CASE(5)
    STR_BUCKET_CASE(6)
    STR_BUCKET_CASE(7)
    STR_BUCKET_CASE(8)
    STR_BUCKET_CASE(9)
    STR_BUCKET_CASE(10)
    STR_BUCKET_CASE(11)
    STR_BUCKET_CASE(12)
    STR_BUCKET_CASE(13)
    STR_BUCKET_CASE(14)
    STR_BUCKET_CASE(15)
    STR_BUCKET_CASE(16)
    STR_BUCKET_CASE(17)
    STR_BUCKET_CASE(18)
    STR_BUCKET_CASE(19)
    STR_BUCKET_CASE(20)
    STR_BUCKET_CASE(21)
    STR_BUCKET_CASE(22)
    STR_BUCKET_CASE(23)
    STR_BUCKET_CASE(24)
#undef STR_BUCKET_CASE
  default:
    fail("invalid heap block tag");
  }
}

} // namespace detail

struct string {
private:
  using handle_t = detail::string_handle;
  static constexpr uint8_t inline_tag = 0;

  // Inline SSO storage: STR_SSO_CAP bytes including the trailing '\0'.
  pmalloc::arr<char, STR_SSO_CAP> inline_;
  size_t len_ = 0;
  // Valid only when tag_ != inline_tag; owns the heap block (block start).
  handle_t heap_{};
  // Usable character capacity (not counting the trailing '\0'). Cached so
  // capacity() is a single load.
  size_t cap_ = STR_SSO_CAP - 1;
  // Cached data pointer: always inline_.data() (tag_ == inline_tag) or heap_.p
  // (tag_ != inline_tag). Kept in sync on every storage transition; fits in
  // the padding up to alignof 64, so sizeof(string) does not grow.
  char *ptr_ = inline_.data();
  // 0 = inline_, otherwise 1 + index into detail::bucket_sizes.
  uint8_t tag_ = inline_tag;

public:
  static constexpr size_t sso_buffer = STR_SSO_CAP - 1;

  static void *operator new(size_t n) {
    // inline_ is alignas(64), so the object itself needs that alignment.
    void *p = pmalloc::pm_malloc_aligned(n, alignof(string));
    if (!p) [[unlikely]]
      throw std::bad_alloc();
    return p;
  }
  static void *operator new[](size_t n) { return operator new(n); }
  static void *operator new(size_t n, std::align_val_t al) {
    void *p = pmalloc::pm_malloc_aligned(n, static_cast<size_t>(al));
    if (!p) [[unlikely]]
      throw std::bad_alloc();
    return p;
  }
  static void *operator new[](size_t n, std::align_val_t al) {
    return operator new(n, al);
  }
  static void operator delete(void *p) noexcept { pmalloc::pm_free(p); }
  static void operator delete[](void *p) noexcept { pmalloc::pm_free(p); }
  static void operator delete(void *p, std::align_val_t) noexcept {
    pmalloc::pm_free(p);
  }
  static void operator delete[](void *p, std::align_val_t) noexcept {
    pmalloc::pm_free(p);
  }

  string() noexcept
      : inline_{}, len_(0), heap_{}, cap_(sso_buffer), ptr_(inline_.data()),
        tag_(inline_tag) {}

  string(const char *s) : string() {
    if (s)
      assign(s, std::strlen(s));
  }

  string(const char *s, size_t n) : string() { assign(s, n); }

  string(size_t n, char c) : string() {
    if (n == 0)
      return;
    ensure_capacity(n);
    char *p = buf();
    std::memset(p, static_cast<unsigned char>(c), n);
    p[n] = '\0';
    len_ = n;
  }

  string(const string &o) : string() { assign(o.buf(), o.len_); }

  string(string &&o) noexcept
      : inline_{}, len_(o.len_), heap_(o.heap_), cap_(o.cap_),
        ptr_(o.tag_ == inline_tag ? inline_.data() : o.ptr_), tag_(o.tag_) {
    if (tag_ == inline_tag) {
      if (len_ != 0)
        std::memcpy(inline_.data(), o.inline_.data(), len_ + 1);
    }
    o.reset_inline();
  }

  ~string() noexcept { release_heap(); }

  string &operator=(const string &o) {
    if (this != &o)
      assign(o.buf(), o.len_);
    return *this;
  }

  string &operator=(string &&o) noexcept {
    if (this != &o) {
      release_heap();
      len_ = o.len_;
      heap_ = o.heap_;
      cap_ = o.cap_;
      tag_ = o.tag_;
      if (tag_ == inline_tag) {
        ptr_ = inline_.data();
        if (len_ != 0)
          std::memcpy(inline_.data(), o.inline_.data(), len_ + 1);
      } else {
        ptr_ = o.ptr_;
      }
      o.reset_inline();
    }
    return *this;
  }

  string &operator=(const char *s) {
    if (!s) {
      clear();
      return *this;
    }
    return assign(s, std::strlen(s));
  }

  string &assign(const char *s, size_t n) {
    if (n == 0) {
      clear();
      return *this;
    }
    detail::check_source(s, n);

    char *old = ptr_;
    size_t off = 0;
    if (source_offset(old, s, n, off)) {
      std::memmove(old, old + off, n);
      old[n] = '\0';
      len_ = n;
      return *this;
    }

    ensure_capacity(n);
    char *p = ptr_;
    std::memcpy(p, s, n);
    p[n] = '\0';
    len_ = n;
    return *this;
  }

  bool is_heap() const noexcept { return tag_ != inline_tag; }

  void allocate(size_t newSize) {
    const size_t len = len_;
    if (newSize < len)
      newSize = len;
    if (newSize <= sso_buffer) {
      if (tag_ != inline_tag) {
        const char *old = buf();
        std::memcpy(inline_.data(), old, len + 1);
        release_heap();
      }
      return;
    }
    const size_t need = detail::checked_add(newSize, 1);
    const uint8_t tag = find_bucket(need);
    if (tag != tag_)
      realloc_to(tag);
  }

  void reserve(size_t n) {
    if (n > capacity())
      ensure_capacity(n);
  }

  void shrink_to_fit() { allocate(len_); }

  static void collect() noexcept {
    pmalloc::pptr::flush_garbage();
    pmalloc::pm_collect();
  }

  void resize(size_t n) {
    const size_t old_len = len_;
    if (n > capacity()) {
      const size_t target = std::max(n, detail::checked_mul(capacity(), 2));
      ensure_capacity(target);
    }
    char *p = ptr_;
    if (n > old_len)
      std::memset(p + old_len, 0, n - old_len);
    p[n] = '\0';
    len_ = n;
  }

  void clear() noexcept {
    len_ = 0;
    ptr_[0] = '\0';
  }

  string &append(const char *s, size_t n) {
    if (n == 0)
      return *this;
    detail::check_source(s, n);

    size_t off = 0;
    const size_t old_len = len_;
    char *base = ptr_;
    const bool alias = source_offset(base, s, n, off);
    const size_t new_len = detail::checked_add(old_len, n);
    char *p = base;
    if (new_len > cap_) {
      ensure_capacity(new_len);
      p = ptr_;
    }
    // For an alias, source_offset() guarantees off + n <= old_len, so the
    // source range [off, off + n) never overlaps the destination at old_len.
    const char *src = alias ? p + off : s;
    std::memcpy(p + old_len, src, n);
    p[new_len] = '\0';
    len_ = new_len;
    return *this;
  }

  string &operator+=(const string &o) { return append(o.buf(), o.len_); }
  string &operator+=(const char *s) {
    return s ? append(s, std::strlen(s)) : *this;
  }
  string &operator+=(char c) {
    const size_t old_len = len_;
    if (old_len == cap_) [[unlikely]]
      ensure_capacity(detail::checked_add(old_len, 1));
    char *p = ptr_;
    p[old_len] = c;
    p[old_len + 1] = '\0';
    len_ = old_len + 1;
    return *this;
  }

  size_t size() const noexcept { return len_; }
  size_t length() const noexcept { return len_; }
  size_t capacity() const noexcept { return cap_; }
  bool empty() const noexcept { return len_ == 0; }
  const char *get() const noexcept { return buf(); }
  const char *c_str() const noexcept { return buf(); }
  char *data() noexcept { return buf(); }

  char &operator[](size_t i) noexcept {
    if (i >= len_) [[unlikely]]
      detail::report_oob(i, len_);
    return buf()[i];
  }
  const char &operator[](size_t i) const noexcept {
    if (i >= len_) [[unlikely]]
      detail::report_oob(i, len_);
    return buf()[i];
  }

  static bool colors_on() { return is_colored_buffer && checkVT100(); }

  static string push_color_rgba(ct c) {
    if (!colors_on())
      return string();
    detail::color_buf tmp;
    const size_t n = detail::format_color(tmp, c);
    return string(tmp.data(), n);
  }

  static string colorEnd() {
    return colors_on() ? string("\x1b[0m", 4) : string();
  }

  pos indexStr(const string &needle_s) const noexcept {
    const size_t h_len = len_;
    const size_t n_len = needle_s.len_;
    if (n_len == 0 || n_len > h_len)
      return pos(-1, -1);

    const char *haystack = buf();
    const char *needle = needle_s.buf();
    const char first = needle[0];

    if (n_len == 1) {
      size_t i = 0;
#if defined(__AVX2__)
      const __m256i fv256 = _mm256_set1_epi8(first);
      for (; h_len - i >= 32; i += 32) {
        const __m256i c = _mm256_loadu_si256(
            reinterpret_cast<const __m256i *>(haystack + i));
        const uint32_t mask =
            static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(c, fv256)));
        if (mask != 0) {
          const size_t m = detail::checked_add(i, detail::ctz(mask));
          return make_pos(m, detail::checked_add(m, 1));
        }
      }
#endif
      const __m128i fv128 = _mm_set1_epi8(first);
      for (; h_len - i >= 16; i += 16) {
        const __m128i c =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(haystack + i));
        const uint32_t mask =
            static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(c, fv128)));
        if (mask != 0) {
          const size_t m = detail::checked_add(i, detail::ctz(mask));
          return make_pos(m, detail::checked_add(m, 1));
        }
      }
      for (; i < h_len; ++i) {
        if (haystack[i] == first)
          return make_pos(i, detail::checked_add(i, 1));
      }
      return pos(-1, -1);
    }

    const char last = needle[n_len - 1];
    const size_t last_off = n_len - 1;
    const size_t mid_len = n_len - 2;
    const size_t candidates = h_len - n_len + 1;
    size_t i = 0;

#if defined(__AVX2__)
    const __m256i first256 = _mm256_set1_epi8(first);
    const __m256i last256 = _mm256_set1_epi8(last);
    for (; candidates - i >= 32; i += 32) {
      const __m256i cf = _mm256_loadu_si256(
          reinterpret_cast<const __m256i *>(haystack + i));
      const __m256i cl = _mm256_loadu_si256(
          reinterpret_cast<const __m256i *>(haystack + i + last_off));
      uint32_t mask = static_cast<uint32_t>(_mm256_movemask_epi8(
          _mm256_and_si256(_mm256_cmpeq_epi8(cf, first256),
                           _mm256_cmpeq_epi8(cl, last256))));
      while (mask != 0) {
        const size_t m = detail::checked_add(i, detail::ctz(mask));
        if (mid_len == 0 ||
            std::memcmp(haystack + m + 1, needle + 1, mid_len) == 0)
          return make_pos(m, detail::checked_add(m, n_len));
        mask &= mask - 1;
      }
    }
#endif

    const __m128i first128 = _mm_set1_epi8(first);
    const __m128i last128 = _mm_set1_epi8(last);
    for (; candidates - i >= 16; i += 16) {
      const __m128i cf =
          _mm_loadu_si128(reinterpret_cast<const __m128i *>(haystack + i));
      const __m128i cl = _mm_loadu_si128(
          reinterpret_cast<const __m128i *>(haystack + i + last_off));
      uint32_t mask = static_cast<uint32_t>(_mm_movemask_epi8(
          _mm_and_si128(_mm_cmpeq_epi8(cf, first128),
                        _mm_cmpeq_epi8(cl, last128))));
      while (mask != 0) {
        const size_t m = detail::checked_add(i, detail::ctz(mask));
        if (mid_len == 0 ||
            std::memcmp(haystack + m + 1, needle + 1, mid_len) == 0)
          return make_pos(m, detail::checked_add(m, n_len));
        mask &= mask - 1;
      }
    }

    for (; i < candidates; ++i) {
      if (haystack[i] == first && haystack[i + last_off] == last &&
          (mid_len == 0 ||
           std::memcmp(haystack + i + 1, needle + 1, mid_len) == 0))
        return make_pos(i, detail::checked_add(i, n_len));
    }
    return pos(-1, -1);
  }

  string mark(pos p) const {
    const size_t h_len = len_;
    if (p._f < 0 || p._e < 0 ||
        static_cast<uint64_t>(p._f) > static_cast<uint64_t>(p._e) ||
        static_cast<uint64_t>(p._e) > static_cast<uint64_t>(h_len))
      return *this;

    const size_t f = static_cast<size_t>(p._f);
    const size_t e = static_cast<size_t>(p._e);

    detail::color_buf open_buf;
    detail::color_buf close_buf;
    size_t open_len = 0;
    size_t close_len = 0;

    if (colors_on()) {
      const size_t clen = detail::format_color(open_buf, ct(255, 0, 130));
      size_t op = detail::buf_append(open_buf, clen, "[", 1);
      op = detail::buf_append(open_buf, op, "\x1b[0m", 4);
      open_len = op;

      size_t cp = detail::buf_append(close_buf, 0, open_buf.data(), clen);
      cp = detail::buf_append(close_buf, cp, "]", 1);
      cp = detail::buf_append(close_buf, cp, "\x1b[0m", 4);
      close_len = cp;
    } else {
      open_buf[0] = '[';
      open_len = 1;
      close_buf[0] = ']';
      close_len = 1;
    }

    const size_t total = detail::checked_add(
        detail::checked_add(h_len, open_len), close_len);

    string r;
    r.reserve(total);
    if (f)
      r.append(get(), f);
    r.append(open_buf.data(), open_len);
    if (e > f)
      r.append(get() + f, e - f);
    r.append(close_buf.data(), close_len);
    if (h_len > e)
      r.append(get() + e, h_len - e);
    return r;
  }

private:
  // Storage allocation size in bytes (including the terminator slot).
  size_t storage_bytes() const noexcept { return cap_ + 1; }

  // Checked access: validates the pptr handle. Used by the public raw-pointer
  // and indexing API (get/c_str/data/operator[]/indexStr).
  char *buf() noexcept {
    if (tag_ == inline_tag)
      return inline_.data();
    char *p = heap_.get();
    if (!p) [[unlikely]]
      detail::fail("stale pptr handle in string");
    return p;
  }

  const char *buf() const noexcept {
    if (tag_ == inline_tag)
      return inline_.data();
    const char *p = heap_.get();
    if (!p) [[unlikely]]
      detail::fail("stale pptr handle in string");
    return p;
  }

  static uint8_t find_bucket(size_t need_bytes) noexcept {
    for (size_t i = 0; i < detail::bucket_count; ++i)
      if (detail::bucket_sizes[i] >= need_bytes)
        return static_cast<uint8_t>(i + 1);
    detail::fail("string size exceeds maximum pptr block bucket");
  }

  // Free the heap block (if any) and become an inline string.
  void release_heap() noexcept {
    if (tag_ != inline_tag) {
      const bool large = storage_bytes() > detail::small_block_max;
      pmalloc::pptr::del(heap_);
      heap_ = {};
      cap_ = sso_buffer;
      ptr_ = inline_.data();
      tag_ = inline_tag;
      // pptr::del defers pm_free() until 512 queued blocks; flush large
      // blocks right away so pmalloc's large cache can reuse them.
      if (large)
        pmalloc::pptr::flush_garbage();
    }
  }

  void reset_inline() noexcept {
    tag_ = inline_tag;
    cap_ = sso_buffer;
    len_ = 0;
    heap_ = {};
    ptr_ = inline_.data();
    inline_[0] = '\0';
  }

  // Move this string into bucket new_tag (new_tag != inline_tag).
  void realloc_to(uint8_t new_tag) {
    const char *old = ptr_;
    const size_t copy = len_ + 1;
    handle_t nh = detail::alloc_block_by_tag(new_tag);
    char *np = nh.get();
    if (!np) [[unlikely]]
      detail::fail("invalid pptr handle after allocation");
    std::memcpy(np, old, copy);
    bool freed_large = false;
    if (tag_ != inline_tag) {
      freed_large = storage_bytes() > detail::small_block_max;
      pmalloc::pptr::del(heap_);
      heap_ = {};
    }
    heap_ = nh;
    cap_ = detail::bucket_sizes[new_tag - 1] - 1;
    ptr_ = np;
    tag_ = new_tag;
    if (freed_large)
      pmalloc::pptr::flush_garbage();
  }

  bool source_offset(const char *base, const char *s, size_t n,
                     size_t &off) const noexcept {
    const size_t len = len_;
    const uintptr_t a = reinterpret_cast<uintptr_t>(s);
    const uintptr_t b = reinterpret_cast<uintptr_t>(base);
    if (a < b)
      return false;
    const uintptr_t delta = a - b;
    // Inside the storage allocation (including bytes past size())?
    if (delta >= storage_bytes())
      return false;
    off = static_cast<size_t>(delta);
    if (off >= len || n > len - off)
      detail::fail("source range outside string");
    return true;
  }

  // Grow to at least want capacity; bucket choice is geometric, so repeated
  // append()/operator+= stay amortized O(1).
  void ensure_capacity(size_t want) {
    if (want <= capacity())
      return;
    const size_t need = detail::checked_add(want, 1);
    realloc_to(find_bucket(need));
  }

  static pos make_pos(size_t f, size_t e) noexcept {
    if (static_cast<uint64_t>(e) >
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
      [[unlikely]]
        detail::fail("index position exceeds int64_t");
    return pos(static_cast<int64_t>(f), static_cast<int64_t>(e));
  }
};

using string_fast = string;

} // namespace str
