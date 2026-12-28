#include "pmalloc_job.hpp"
#include <cstdio>
#include <cstdint>

static double f64NowMs() noexcept {
    static LARGE_INTEGER liFreq = [] {
        LARGE_INTEGER f{};
        ::QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER liNow{};
    ::QueryPerformanceCounter(&liNow);
    return static_cast<double>(liNow.QuadPart) * 1000.0 / static_cast<double>(liFreq.QuadPart);
}

int main() {
    constexpr size_t u64W = 10000;
    constexpr size_t u64H = 10000;
    constexpr size_t u64Stride = u64W + 1;
    constexpr size_t u64TotalChars = u64W * u64H;
    constexpr size_t u64BufBytes = u64H * u64Stride;

    char* pBuf = static_cast<char*>(pmalloc::pm_malloc(u64BufBytes));
    if (!pBuf) return 1;

    pmalloc::ext::job::Tp jobPool(16);

    constexpr char arrPalette[] = " .:-=+*#%@";
    constexpr size_t u64PalLen = sizeof(arrPalette) - 1;

    double f64T0 = f64NowMs();

    jobPool.parallel_for(0, u64TotalChars, [pBuf](size_t u64Idx) noexcept {
        size_t u64Y = u64Idx / u64W;
        size_t u64X = u64Idx % u64W;
        size_t u64Pos = u64Y * u64Stride + u64X;
        pBuf[u64Pos] = arrPalette[(u64X + u64Y) % u64PalLen];
        if (u64X == u64W - 1) {
            pBuf[u64Pos + 1] = '\n';
        }
    });

    double f64T1 = f64NowMs();

    HANDLE hOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD u32Written = 0;
    ::WriteFile(hOut, pBuf, static_cast<DWORD>(u64BufBytes), &u32Written, nullptr);

    double f64T2 = f64NowMs();

    std::fprintf(stderr,
        "\n[1000x1000] fill: %.3f ms | terminal flush: %.3f ms | bytes: %lu\n",
        f64T1 - f64T0,
        f64T2 - f64T1,
        static_cast<unsigned long>(u32Written));

    pmalloc::pm_free(pBuf);
    return 0;
}
