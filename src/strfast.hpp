#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>
#include <new>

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

struct block {
  char *p;
  size_t cap;
};

inline void check_size(size_t chars) {
  if (chars >= (SIZE_MAX >> 1)) [[unlikely]]
    throw std::bad_alloc();
}

inline block alloc_block(size_t chars, bool zero = false) {
  check_size(chars);
  char *p = static_cast<char *>(zero ? pmalloc::pm_calloc(chars + 1, 1)
                                     : pmalloc::pm_malloc(chars + 1));
  if (!p) [[unlikely]]
    throw std::bad_alloc();
  return {p, pmalloc::pm_usable_size(p) - 1};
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

inline char *write_u8(char *dst, uint8_t v) noexcept {
  if (v >= 100) {
    *dst++ = static_cast<char>('0' + v / 100);
    v %= 100;
    *dst++ = static_cast<char>('0' + v / 10);
    *dst++ = static_cast<char>('0' + v % 10);
  } else if (v >= 10) {
    *dst++ = static_cast<char>('0' + v / 10);
    *dst++ = static_cast<char>('0' + v % 10);
  } else {
    *dst++ = static_cast<char>('0' + v);
  }
  return dst;
}

inline size_t format_color(char *out, ct c) noexcept {
  static constexpr char prefix[] = "\x1b[38;2;255;255;255m\x1b[48;2;";
  constexpr size_t plen = sizeof(prefix) - 1;
  std::memcpy(out, prefix, plen);
  char *p = out + plen;
  p = write_u8(p, c.r);
  *p++ = ';';
  p = write_u8(p, c.g);
  *p++ = ';';
  p = write_u8(p, c.b);
  *p++ = 'm';
  return static_cast<size_t>(p - out);
}

}

struct string {
  static constexpr size_t sso_buffer = STR_SSO_CAP - 1;

  char *ptr;
  size_t len;
  size_t cap;
  char buf[STR_SSO_CAP];

  static void *operator new(size_t n) {
    void *p = pmalloc::pm_malloc(n);
    if (!p) [[unlikely]]
      throw std::bad_alloc();
    return p;
  }
  static void *operator new[](size_t n) { return operator new(n); }
  static void operator delete(void *p) noexcept { pmalloc::pm_free(p); }
  static void operator delete[](void *p) noexcept { pmalloc::pm_free(p); }

  string() noexcept : ptr(buf), len(0), cap(sso_buffer) { buf[0] = '\0'; }

  string(const char *s) : ptr(buf), len(0), cap(sso_buffer) {
    buf[0] = '\0';
    if (s)
      assign(s, std::strlen(s));
  }

  string(const char *s, size_t n) : ptr(buf), len(0), cap(sso_buffer) {
    buf[0] = '\0';
    assign(s, n);
  }

  string(size_t n, char c) : ptr(buf), len(0), cap(sso_buffer) {
    if (n > sso_buffer) {
      detail::block b = detail::alloc_block(n, c == 0);
      ptr = b.p;
      cap = b.cap;
      if (c != 0)
        std::memset(ptr, c, n);
    } else if (n) {
      std::memset(buf, c, n);
    }
    len = n;
    ptr[len] = '\0';
  }

  string(const string &o) : ptr(buf), len(0), cap(sso_buffer) {
    buf[0] = '\0';
    assign(o.ptr, o.len);
  }

  string(string &&o) noexcept : ptr(buf), len(0), cap(sso_buffer) {
    buf[0] = '\0';
    take(o);
  }

  ~string() noexcept { release(); }

  string &operator=(const string &o) {
    if (this != &o)
      assign(o.ptr, o.len);
    return *this;
  }

  string &operator=(string &&o) noexcept {
    if (this != &o) {
      release();
      take(o);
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
    if (n <= cap) {
      if (n)
        std::memmove(ptr, s, n);
      len = n;
      ptr[len] = '\0';
      return *this;
    }
    detail::block b = detail::alloc_block(n);
    std::memcpy(b.p, s, n);
    b.p[n] = '\0';
    if (is_heap())
      pmalloc::pm_free(ptr);
    ptr = b.p;
    cap = b.cap;
    len = n;
    return *this;
  }

  bool is_heap() const noexcept { return ptr != buf; }

  void allocate(size_t newSize) {
    if (newSize < len)
      newSize = len;
    if (newSize <= sso_buffer) {
      if (is_heap()) {
        char *old = ptr;
        std::memcpy(buf, old, len + 1);
        pmalloc::pm_free(old);
        ptr = buf;
      }
      cap = sso_buffer;
      return;
    }
    set_capacity(newSize);
  }

  void reserve(size_t n) {
    if (n > cap)
      set_capacity(n);
  }

  void shrink_to_fit() { allocate(len); }

  static void collect() noexcept { pmalloc::pm_collect(); }

  void resize(size_t n) {
    if (n > cap) {
      detail::block b = detail::alloc_block(std::max(n, cap * 2), true);
      if (len)
        std::memcpy(b.p, ptr, len);
      if (is_heap())
        pmalloc::pm_free(ptr);
      ptr = b.p;
      cap = b.cap;
    } else if (n > len) {
      std::memset(ptr + len, 0, n - len);
    }
    len = n;
    ptr[len] = '\0';
  }

  void clear() noexcept {
    len = 0;
    ptr[0] = '\0';
  }

  string &append(const char *s, size_t n) {
    if (n == 0)
      return *this;

    const uintptr_t a = reinterpret_cast<uintptr_t>(s);
    const uintptr_t b = reinterpret_cast<uintptr_t>(ptr);
    const bool alias = a >= b && a <= b + len;
    const size_t off = alias ? static_cast<size_t>(a - b) : 0;

    size_t l = len;
    if (l + n > cap) [[unlikely]]
      grow(l + n);

    char *p = ptr;
    if (alias) [[unlikely]]
      std::memmove(p + l, p + off, n);
    else
      std::memcpy(p + l, s, n);

    l += n;
    p[l] = '\0';
    len = l;
    return *this;
  }

  string &operator+=(const string &o) { return append(o.ptr, o.len); }
  string &operator+=(const char *s) {
    return s ? append(s, std::strlen(s)) : *this;
  }
  string &operator+=(char c) {
    size_t l = len;
    if (l == cap) [[unlikely]]
      grow(l + 1);
    char *p = ptr;
    p[l] = c;
    p[l + 1] = '\0';
    len = l + 1;
    return *this;
  }

  size_t size() const noexcept { return len; }
  size_t length() const noexcept { return len; }
  size_t capacity() const noexcept { return cap; }
  bool empty() const noexcept { return len == 0; }
  const char *get() const noexcept { return ptr; }
  const char *c_str() const noexcept { return ptr; }
  char *data() noexcept { return ptr; }
  char &operator[](size_t i) noexcept { return ptr[i]; }
  const char &operator[](size_t i) const noexcept { return ptr[i]; }

  static bool colors_on() { return is_colored_buffer && checkVT100(); }

  static string push_color_rgba(ct c) {
    if (!colors_on())
      return string();
    char tmp[48];
    const size_t n = detail::format_color(tmp, c);
    return string(tmp, n);
  }

  static string colorEnd() {
    return colors_on() ? string("\x1b[0m", 4) : string();
  }

  pos indexStr(const string &needle_s) const noexcept {
    const size_t n_len = needle_s.len;
    const size_t h_len = len;
    if (n_len == 0 || n_len > h_len)
      return pos(-1, -1);

    const char *haystack = ptr;
    const char *needle = needle_s.ptr;
    const char first = needle[0];

    if (n_len == 1) {
      size_t i = 0;
#if defined(__AVX2__)
      const __m256i fv256 = _mm256_set1_epi8(first);
      for (; i + 32 <= h_len; i += 32) {
        const __m256i c = _mm256_loadu_si256(
            reinterpret_cast<const __m256i *>(haystack + i));
        const uint32_t mask =
            static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(c, fv256)));
        if (mask != 0) {
          const size_t m = i + detail::ctz(mask);
          return pos(static_cast<int64_t>(m), static_cast<int64_t>(m + 1));
        }
      }
#endif
      const __m128i fv128 = _mm_set1_epi8(first);
      for (; i + 16 <= h_len; i += 16) {
        const __m128i c =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(haystack + i));
        const uint32_t mask =
            static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(c, fv128)));
        if (mask != 0) {
          const size_t m = i + detail::ctz(mask);
          return pos(static_cast<int64_t>(m), static_cast<int64_t>(m + 1));
        }
      }
      for (; i < h_len; ++i) {
        if (haystack[i] == first)
          return pos(static_cast<int64_t>(i), static_cast<int64_t>(i + 1));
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
    for (; i + 32 <= candidates; i += 32) {
      const __m256i cf = _mm256_loadu_si256(
          reinterpret_cast<const __m256i *>(haystack + i));
      const __m256i cl = _mm256_loadu_si256(
          reinterpret_cast<const __m256i *>(haystack + i + last_off));
      uint32_t mask = static_cast<uint32_t>(_mm256_movemask_epi8(
          _mm256_and_si256(_mm256_cmpeq_epi8(cf, first256),
                           _mm256_cmpeq_epi8(cl, last256))));
      while (mask != 0) {
        const size_t m = i + detail::ctz(mask);
        if (mid_len == 0 ||
            std::memcmp(haystack + m + 1, needle + 1, mid_len) == 0)
          return pos(static_cast<int64_t>(m),
                     static_cast<int64_t>(m + n_len));
        mask &= mask - 1;
      }
    }
#endif

    const __m128i first128 = _mm_set1_epi8(first);
    const __m128i last128 = _mm_set1_epi8(last);
    for (; i + 16 <= candidates; i += 16) {
      const __m128i cf =
          _mm_loadu_si128(reinterpret_cast<const __m128i *>(haystack + i));
      const __m128i cl = _mm_loadu_si128(
          reinterpret_cast<const __m128i *>(haystack + i + last_off));
      uint32_t mask = static_cast<uint32_t>(_mm_movemask_epi8(
          _mm_and_si128(_mm_cmpeq_epi8(cf, first128),
                        _mm_cmpeq_epi8(cl, last128))));
      while (mask != 0) {
        const size_t m = i + detail::ctz(mask);
        if (mid_len == 0 ||
            std::memcmp(haystack + m + 1, needle + 1, mid_len) == 0)
          return pos(static_cast<int64_t>(m),
                     static_cast<int64_t>(m + n_len));
        mask &= mask - 1;
      }
    }

    for (; i < candidates; ++i) {
      if (haystack[i] == first && haystack[i + last_off] == last &&
          (mid_len == 0 ||
           std::memcmp(haystack + i + 1, needle + 1, mid_len) == 0))
        return pos(static_cast<int64_t>(i), static_cast<int64_t>(i + n_len));
    }
    return pos(-1, -1);
  }

  string mark(pos p) const {
    if (p._f < 0 || p._e < 0 || static_cast<size_t>(p._e) > len || p._f > p._e)
      return *this;

    char open_buf[64];
    char close_buf[64];
    size_t open_len = 0;
    size_t close_len = 0;

    if (colors_on()) {
      const size_t clen = detail::format_color(open_buf, ct(255, 0, 130));
      open_buf[clen] = '[';
      std::memcpy(open_buf + clen + 1, "\x1b[0m", 4);
      open_len = clen + 5;

      std::memcpy(close_buf, open_buf, clen);
      close_buf[clen] = ']';
      std::memcpy(close_buf + clen + 1, "\x1b[0m", 4);
      close_len = clen + 5;
    } else {
      open_buf[0] = '[';
      open_len = 1;
      close_buf[0] = ']';
      close_len = 1;
    }

    const size_t f = static_cast<size_t>(p._f);
    const size_t e = static_cast<size_t>(p._e);
    const size_t total = len + open_len + close_len;

    string r;
    r.reserve(total);
    char *dst = r.ptr;
    if (f) {
      std::memcpy(dst, ptr, f);
      dst += f;
    }
    std::memcpy(dst, open_buf, open_len);
    dst += open_len;
    if (e > f) {
      std::memcpy(dst, ptr + f, e - f);
      dst += e - f;
    }
    std::memcpy(dst, close_buf, close_len);
    dst += close_len;
    if (len > e) {
      std::memcpy(dst, ptr + e, len - e);
      dst += len - e;
    }
    *dst = '\0';
    r.len = total;
    return r;
  }

private:
  void set_capacity(size_t want) {
    if (is_heap()) {
      detail::check_size(want);
      char *np = static_cast<char *>(pmalloc::pm_realloc(ptr, want + 1));
      if (!np) [[unlikely]]
        throw std::bad_alloc();
      ptr = np;
      cap = pmalloc::pm_usable_size(np) - 1;
    } else {
      detail::block b = detail::alloc_block(want);
      std::memcpy(b.p, buf, len + 1);
      ptr = b.p;
      cap = b.cap;
    }
  }

  void grow(size_t need) { set_capacity(std::max(need, cap * 2)); }

  void release() noexcept {
    if (is_heap())
      pmalloc::pm_free(ptr);
    ptr = buf;
    len = 0;
    cap = sso_buffer;
    buf[0] = '\0';
  }

  void take(string &o) noexcept {
    if (o.is_heap()) {
      ptr = o.ptr;
      len = o.len;
      cap = o.cap;
    } else {
      std::memcpy(buf, o.buf, o.len + 1);
      ptr = buf;
      len = o.len;
      cap = sso_buffer;
    }
    o.ptr = o.buf;
    o.len = 0;
    o.cap = sso_buffer;
    o.buf[0] = '\0';
  }
};

using string_fast = string;

}