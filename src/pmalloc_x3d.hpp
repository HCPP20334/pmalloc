#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
#include "pmalloc_win.hpp"
#include <intrin.h>
inline void x3d_cpuid_(unsigned leaf, int r[4]) { __cpuid(r, static_cast<int>(leaf)); }
#else
#include "pmalloc_posix.hpp"
#include <cpuid.h>
inline void x3d_cpuid_(unsigned leaf, int r[4]) { __cpuid(leaf, r[0], r[1], r[2], r[3]); }
#endif

static_assert(pmalloc::kHeader % 64 == 0, "segment header must keep the first block 64-byte aligned");

namespace x3d {

    struct flags {
        uint8_t u8AMD_CPU = 0;
        uint8_t u8AMD_CPU_X3D_ENABLE = 0;
        uint8_t u8AMD_CPU_ALIGN_MEMORY_PATTERN = 0;
    };
    inline flags f;

    struct data {
        uint64_t MB = 1024ull * 1024ull;
        uint64_t u64X3D_MEMORY_CACHE = 96ull * 1024ull * 1024ull;
        std::atomic<uint64_t> u64CacheMiss{ 0 };
    };
    inline data d;

    inline void init(bool align64 = true) noexcept {
        int r[4] = {};
        x3d_cpuid_(0, r);
        char vendor[13] = {};
        std::memcpy(vendor + 0, &r[1], 4);
        std::memcpy(vendor + 4, &r[3], 4);
        std::memcpy(vendor + 8, &r[2], 4);
        f.u8AMD_CPU = std::strcmp(vendor, "AuthenticAMD") == 0;

        char brand[49] = {};
        x3d_cpuid_(0x80000000u, r);
        if (static_cast<unsigned>(r[0]) >= 0x80000004u) {
            for (int i = 0; i < 3; ++i) {
                x3d_cpuid_(0x80000002u + i, r);
                std::memcpy(brand + i * 16, r, 16);
            }
        }
        f.u8AMD_CPU_X3D_ENABLE = f.u8AMD_CPU && std::strstr(brand, "X3D") != nullptr;
        f.u8AMD_CPU_ALIGN_MEMORY_PATTERN = align64;
    }

    inline std::size_t round_size_(std::size_t sz) noexcept {
        if (!f.u8AMD_CPU_ALIGN_MEMORY_PATTERN || sz <= 32 || sz > ~static_cast<std::size_t>(63)) return sz;
        return (sz + 63) & ~static_cast<std::size_t>(63);
    }

    inline void* pm_alloc_x3d(std::size_t sz) noexcept {
        if (sz > d.u64X3D_MEMORY_CACHE) d.u64CacheMiss.fetch_add(1, std::memory_order_relaxed);
        return pmalloc::pm_malloc(round_size_(sz));
    }

    inline void pm_free_x3d(void* p) noexcept {
        pmalloc::pm_free(p);
    }

    struct pool {
        pmalloc::vec<void*> _ps;
        std::size_t cap = 0;
        std::size_t block = 0;

        pool() = default;
        pool(const pool&) = delete;
        pool& operator=(const pool&) = delete;

        template <std::size_t sz_max>
        bool x_pull(std::uint64_t budget = 0) {
            static_assert(sz_max > 0, "block size must be > 0");
            clear();
            if (budget == 0) budget = d.u64X3D_MEMORY_CACHE / 2;
            const std::size_t stride = round_size_(sz_max);
            const std::size_t count = static_cast<std::size_t>(budget / sz_max);
            _ps.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                void* p = pmalloc::pm_malloc(stride);
                if (!p) { clear(); return false; }
                _ps.push(p);
            }
            block = stride;
            cap = _ps.size();
            return true;
        }

        void* get(std::size_t index) const noexcept {
            return index < cap ? _ps.data()[index] : nullptr;
        }

        void clear() noexcept {
            for (void* p : _ps) pmalloc::pm_free(p);
            _ps.reset();
            cap = 0;
            block = 0;
        }
    };
    inline pool pl;

}