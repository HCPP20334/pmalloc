#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <limits>
#include <new>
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

What it uses from pmalloc's safe API:
  * pmalloc::ptype::vec_t<char, STR_SSO_CAP>  (pmalloc::vec layout, explicit
    inline capacity) as the only string storage: inline SSO buffer, heap via
    pmalloc, bounds-checked operator[], generation-checked references and
    automatic cleanup. The trailing '\0' is stored as the last vec_t element,
    so size() = storage.size() - 1 and capacity() = storage.capacity() - 1.
  * pmalloc::arr<char, 64> for temporary color buffers: bounds-checked
    operator[] for every write.
  * pmalloc::type<size_t> for checked length / capacity arithmetic: unsigned
    overflow aborts via pmalloc instead of wrapping.
  * operator new/delete for string objects go through pm_malloc_aligned /
    pm_free, since vec_t is alignas(64).

Bounds and contract checks:
  * operator[] is bounds-checked: i >= size() aborts with a pmalloc diagnostic.
  * Internal copies, SIMD scans and memcmp ranges are bounded by size() and
    checked lengths; bulk storage changes go only through vec_t methods.
  * null source with non-zero length, source ranges outside the string (also
    pointers into the storage allocation past size()), and size/capacity
    overflow abort instead of causing UB.
  * Raw pointers returned by get(), c_str() and data() follow ordinary C++
    rules, as with the rest of pmalloc's safe API.

Differences from strfast.hpp:
  * Buffer access is checked; capacity() is the exact vec_t capacity (not
    pm_usable_size) and bulk operations copy element-by-element through vec_t.
  * Allocator failures abort inside pmalloc::vec_t instead of throwing
    std::bad_alloc (operator new for string objects still throws bad_alloc).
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

} // namespace detail

struct string {
private:
  using storage_t = pmalloc::ptype::vec_t<char, STR_SSO_CAP>;
  storage_t storage_;

public:
  static constexpr size_t sso_buffer = STR_SSO_CAP - 1;

  static void *operator new(size_t n) {
    // vec_t is alignas(64), so the object itself needs that alignment.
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

  string() noexcept { storage_.push_back('\0'); }

  string(const char *s) {
    storage_.push_back('\0');
    if (s)
      assign(s, std::strlen(s));
  }

  string(const char *s, size_t n) {
    storage_.push_back('\0');
    assign(s, n);
  }

  string(size_t n, char c) {
    storage_.push_back('\0');
    ensure_capacity(n);
    storage_.pop_back();
    for (size_t i = 0; i < n; ++i)
      storage_.push_back(c);
    storage_.push_back('\0');
  }

  string(const string &o) {
    storage_.push_back('\0');
    assign(o.get(), o.size());
  }

  string(string &&o) noexcept : storage_(std::move(o.storage_)) {
    o.storage_.push_back('\0');
  }

  ~string() noexcept = default;

  string &operator=(const string &o) {
    if (this != &o)
      assign(o.get(), o.size());
    return *this;
  }

  string &operator=(string &&o) noexcept {
    if (this != &o) {
      storage_ = std::move(o.storage_);
      o.storage_.push_back('\0');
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

    size_t off = 0;
    const size_t old_len = size();
    if (source_offset(s, n, off)) {
      std::memmove(storage_.data(), storage_.data() + off, n);
      storage_[n] = '\0';
      if (old_len > n)
        storage_.erase(n + 1, old_len - n);
      return *this;
    }

    ensure_capacity(n);
    storage_.clear();
    for (size_t i = 0; i < n; ++i)
      storage_.push_back(s[i]);
    storage_.push_back('\0');
    return *this;
  }

  bool is_heap() const noexcept { return capacity() > sso_buffer; }

  void allocate(size_t newSize) {
    const size_t len = size();
    if (newSize < len)
      newSize = len;
    storage_t tmp;
    tmp.reserve(detail::checked_add(newSize, 1));
    for (size_t i = 0; i < len; ++i)
      tmp.push_back(storage_[i]);
    tmp.push_back('\0');
    storage_ = std::move(tmp);
  }

  void reserve(size_t n) {
    if (n > capacity())
      ensure_capacity(n);
  }

  void shrink_to_fit() { allocate(size()); }

  static void collect() noexcept { pmalloc::pm_collect(); }

  void resize(size_t n) {
    const size_t old_len = size();
    if (n > capacity()) {
      const size_t target = std::max(n, detail::checked_mul(capacity(), 2));
      ensure_capacity(target);
    }
    if (n > old_len) {
      for (size_t i = old_len; i < n; ++i)
        storage_.push_back('\0');
    } else if (n < old_len) {
      storage_[n] = '\0';
      storage_.erase(n + 1, old_len - n);
    }
  }

  void clear() noexcept {
    const size_t len = size();
    if (len != 0)
      storage_.erase(0, len);
  }

  string &append(const char *s, size_t n) {
    if (n == 0)
      return *this;
    detail::check_source(s, n);

    size_t off = 0;
    const size_t old_len = size();
    const bool alias = source_offset(s, n, off);
    const size_t new_len = detail::checked_add(old_len, n);
    grow(new_len);

    const char *src = alias ? storage_.data() + off : s;
    // Overwrite the trailing '\0' (always storage_[size()]) with the first
    // appended char, then append the remaining bytes and a new terminator.
    // src[0] can only alias storage_[off] with off < old_len, so this write
    // never clobbers unread source bytes.
    storage_[old_len] = src[0];
    for (size_t i = 1; i < n; ++i)
      storage_.push_back(src[i]);
    storage_.push_back('\0');
    return *this;
  }

  string &operator+=(const string &o) { return append(o.get(), o.size()); }
  string &operator+=(const char *s) {
    return s ? append(s, std::strlen(s)) : *this;
  }
  string &operator+=(char c) {
    const size_t old_len = size();
    const size_t new_len = detail::checked_add(old_len, 1);
    grow(new_len);
    storage_[old_len] = c;
    storage_.push_back('\0');
    return *this;
  }

  size_t size() const noexcept { return storage_.size() - 1; }
  size_t length() const noexcept { return size(); }
  size_t capacity() const noexcept { return storage_.capacity() - 1; }
  bool empty() const noexcept { return storage_.size() == 1; }
  const char *get() const noexcept { return storage_.data(); }
  const char *c_str() const noexcept { return storage_.data(); }
  char *data() noexcept { return storage_.data(); }

  char &operator[](size_t i) noexcept {
    if (i >= size()) [[unlikely]]
      storage_t::report_oob(i, size(), PPTR_RETADDR());
    return storage_[i];
  }
  const char &operator[](size_t i) const noexcept {
    if (i >= size()) [[unlikely]]
      storage_t::report_oob(i, size(), PPTR_RETADDR());
    return storage_[i];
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
    const size_t h_len = size();
    const size_t n_len = needle_s.size();
    if (n_len == 0 || n_len > h_len)
      return pos(-1, -1);

    const char *haystack = storage_.data();
    const char *needle = needle_s.storage_.data();
    const char first = needle_s[0];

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
        if (storage_[i] == first)
          return make_pos(i, detail::checked_add(i, 1));
      }
      return pos(-1, -1);
    }

    const char last = needle_s[n_len - 1];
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
      if (storage_[i] == first && storage_[i + last_off] == last &&
          (mid_len == 0 ||
           std::memcmp(haystack + i + 1, needle + 1, mid_len) == 0))
        return make_pos(i, detail::checked_add(i, n_len));
    }
    return pos(-1, -1);
  }

  string mark(pos p) const {
    const size_t h_len = size();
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
  bool source_offset(const char *s, size_t n, size_t &off) const noexcept {
    const size_t len = size();
    const uintptr_t a = reinterpret_cast<uintptr_t>(s);
    const uintptr_t b = reinterpret_cast<uintptr_t>(storage_.data());
    if (a < b)
      return false;
    const uintptr_t delta = a - b;
    // Inside the storage allocation (including bytes past size())?
    if (delta >= storage_.capacity())
      return false;
    off = static_cast<size_t>(delta);
    if (off >= len || n > len - off)
      detail::fail("source range outside string");
    return true;
  }

  void ensure_capacity(size_t want) {
    if (want <= capacity())
      return;
    storage_.reserve(detail::checked_add(want, 1));
  }

  // Same growth policy as strfast.hpp's grow(): at least double capacity so
  // repeated append()/operator+= stay amortized O(1) instead of O(n^2).
  void grow(size_t need) {
    if (need <= capacity())
      return;
    ensure_capacity(std::max(need, detail::checked_mul(capacity(), 2)));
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
