// LD_PRELOAD allocator shim for pmalloc (v0.9 POSIX header, audit-fixed).
// Exports the C malloc API and C++ global new/delete so that threaded
// benchmarks (which mostly use operator new / std containers) exercise pmalloc.

#include "pmalloc_posix.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <malloc.h>
#include <new>

#define PM_EXPORT __attribute__((visibility("default")))

namespace {

inline std::size_t norm_align(std::size_t a) noexcept {
  return a < sizeof(void *) ? sizeof(void *) : a;
}

inline void *alloc_aligned(std::size_t n, std::size_t a) noexcept {
  if (a == 0 || (a & (a - 1)) != 0)
    return nullptr;
  return pmalloc::pm_malloc_aligned(n, norm_align(a));
}

inline void *new_impl(std::size_t n) noexcept {
  return pmalloc::pm_malloc(n == 0 ? 1 : n);
}

} // namespace

extern "C" {

PM_EXPORT void *malloc(std::size_t size) noexcept {
  return pmalloc::pm_malloc(size);
}

PM_EXPORT void free(void *p) noexcept {
  pmalloc::pm_free(p);
}

PM_EXPORT void *calloc(std::size_t n, std::size_t size) noexcept {
  return pmalloc::pm_calloc(n, size);
}

PM_EXPORT void *realloc(void *p, std::size_t size) noexcept {
  return pmalloc::pm_realloc(p, size);
}

PM_EXPORT void *reallocarray(void *p, std::size_t n, std::size_t size) noexcept {
  if (size != 0 && n > SIZE_MAX / size) {
    errno = ENOMEM;
    return nullptr;
  }
  return pmalloc::pm_realloc(p, n * size);
}

PM_EXPORT int posix_memalign(void **memptr, std::size_t alignment,
                            std::size_t size) noexcept {
  if (memptr == nullptr || alignment < sizeof(void *) ||
      (alignment & (alignment - 1)) != 0)
    return EINVAL;
  void *p = pmalloc::pm_malloc_aligned(size, alignment);
  if (!p)
    return ENOMEM;
  *memptr = p;
  return 0;
}

PM_EXPORT void *aligned_alloc(std::size_t alignment,
                              std::size_t size) noexcept {
  void *p = alloc_aligned(size, alignment);
  if (!p)
    errno = (alignment == 0 || (alignment & (alignment - 1)) != 0) ? EINVAL
                                                                   : ENOMEM;
  return p;
}

PM_EXPORT void *memalign(std::size_t alignment, std::size_t size) noexcept {
  void *p = alloc_aligned(size, alignment);
  if (!p)
    errno = EINVAL;
  return p;
}

PM_EXPORT void *valloc(std::size_t size) noexcept {
  return alloc_aligned(size, 4096);
}

PM_EXPORT void *pvalloc(std::size_t size) noexcept {
  const std::size_t ps = 4096;
  if (size > SIZE_MAX - (ps - 1)) {
    errno = ENOMEM;
    return nullptr;
  }
  std::size_t rounded = size == 0 ? ps : ((size + ps - 1) & ~(ps - 1));
  return alloc_aligned(rounded, ps);
}

PM_EXPORT std::size_t malloc_usable_size(void *p) noexcept {
  return pmalloc::pm_usable_size(p);
}

PM_EXPORT int malloc_trim(std::size_t) noexcept {
  pmalloc::pm_collect();
  return 0;
}

PM_EXPORT void malloc_stats(void) noexcept {}

} // extern "C"

// ---- C++ global allocation functions -------------------------------------

PM_EXPORT void *operator new(std::size_t n) {
  void *p = new_impl(n);
  if (!p)
    throw std::bad_alloc();
  return p;
}

PM_EXPORT void *operator new[](std::size_t n) {
  return ::operator new(n);
}

PM_EXPORT void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
  return new_impl(n);
}

PM_EXPORT void *operator new[](std::size_t n, const std::nothrow_t &) noexcept {
  return new_impl(n);
}

PM_EXPORT void operator delete(void *p) noexcept { pmalloc::pm_free(p); }
PM_EXPORT void operator delete[](void *p) noexcept { pmalloc::pm_free(p); }
PM_EXPORT void operator delete(void *p, std::size_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete[](void *p, std::size_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete(void *p, const std::nothrow_t &) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete[](void *p, const std::nothrow_t &) noexcept {
  pmalloc::pm_free(p);
}

PM_EXPORT void *operator new(std::size_t n, std::align_val_t al) {
  void *p = alloc_aligned(n == 0 ? 1 : n, static_cast<std::size_t>(al));
  if (!p)
    throw std::bad_alloc();
  return p;
}

PM_EXPORT void *operator new[](std::size_t n, std::align_val_t al) {
  return ::operator new(n, al);
}

PM_EXPORT void *operator new(std::size_t n, std::align_val_t al,
                             const std::nothrow_t &) noexcept {
  return alloc_aligned(n == 0 ? 1 : n, static_cast<std::size_t>(al));
}

PM_EXPORT void *operator new[](std::size_t n, std::align_val_t al,
                               const std::nothrow_t &) noexcept {
  return alloc_aligned(n == 0 ? 1 : n, static_cast<std::size_t>(al));
}

PM_EXPORT void operator delete(void *p, std::align_val_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete[](void *p, std::align_val_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete(void *p, std::size_t,
                               std::align_val_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete[](void *p, std::size_t,
                                 std::align_val_t) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete(void *p, std::align_val_t,
                               const std::nothrow_t &) noexcept {
  pmalloc::pm_free(p);
}
PM_EXPORT void operator delete[](void *p, std::align_val_t,
                                 const std::nothrow_t &) noexcept {
  pmalloc::pm_free(p);
}
