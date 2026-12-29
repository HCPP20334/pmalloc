#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <malloc.h>
#include <new>
#include <thread>
#include <vector>

struct alignas(256) Over256 { int x; };

int main() {
  if (!dlsym(RTLD_DEFAULT, "malloc")) { std::puts("no malloc"); return 1; }
  // find whether our shim is first in maps
  FILE *f = std::fopen("/proc/self/maps", "r");
  char line[512]; bool found = false;
  while (f && std::fgets(line, sizeof line, f)) {
    if (std::strstr(line, "libpmalloc.so")) { found = true; break; }
  }
  if (f) std::fclose(f);
  std::printf("libpmalloc mapped: %s\n", found ? "yes" : "no");

  // C API sanity
  void *p = std::malloc(100);
  std::memset(p, 0xAB, 100);
  p = std::realloc(p, 5000);
  if (!p || static_cast<unsigned char*>(p)[99] != 0xAB) { std::puts("realloc FAIL"); return 2; }
  std::free(p);
  unsigned char *z = static_cast<unsigned char*>(std::calloc(256, 16));
  for (int i = 0; i < 256 * 16; ++i) if (z[i]) { std::puts("calloc FAIL"); return 3; }
  std::free(z);

  const std::size_t aligns[] = {8, 16, 32, 64, 128, 256, 1024, 4096, 32768};
  for (std::size_t a : aligns) {
    for (std::size_t sz : {std::size_t(1), std::size_t(17), std::size_t(100), std::size_t(1000), std::size_t(9000), std::size_t(70000)}) {
      void *q = nullptr;
      int rc = posix_memalign(&q, a, sz);
      if (rc != 0 || !q || (reinterpret_cast<std::uintptr_t>(q) & (a - 1)) != 0) {
        std::printf("posix_memalign FAIL a=%zu sz=%zu rc=%d q=%p\n", a, sz, rc, q);
        return 4;
      }
      std::memset(q, 0x5A, sz);
      if (malloc_usable_size(q) < sz) { std::printf("usable FAIL a=%zu sz=%zu us=%zu\n", a, sz, malloc_usable_size(q)); return 5; }
      std::free(q);
    }
  }
  // C++ API sanity
  Over256 *o = new Over256{7};
  if ((reinterpret_cast<std::uintptr_t>(o) & 255) != 0 || o->x != 7) { std::puts("aligned new FAIL"); return 6; }
  delete o;
  {
    std::vector<std::thread> ts;
    for (int t = 0; t < 8; ++t) ts.emplace_back([t] {
      std::vector<void*> v;
      for (int i = 0; i < 20000; ++i) v.push_back(::operator new((i * 37 + t) % 1500 + 1));
      for (void *x : v) ::operator delete(x);
    });
    for (auto &t : ts) t.join();
  }
  std::puts("PM_SHIM_OK");
  return 0;
}
