#!/usr/bin/env python3
"""Generate REPORT.md from results-final.csv (mimalloc-bench, WSL2)."""
import os, sys, math
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analyze

HERE = os.path.dirname(os.path.abspath(__file__))
CSV = os.path.join(HERE, "results-final.csv")
OUT = os.path.join(HERE, "REPORT.md")

def f2(x):
    return f"{x:.2f}"

def main():
    data, tests, allocs = analyze.parse([CSV])
    pref = ["pm", "je", "sn", "tcg", "mi", "sys"]
    allocs = [a for a in pref if a in allocs]
    med = lambda t, a, k: analyze.med(data[(t, a)][k]) if (t, a) in data else float("nan")

    L = []
    L.append("# pmalloc vs jemalloc / snmalloc / tcmalloc / mimalloc / glibc — mimalloc-bench")
    L.append("")
    L.append("Дата: 2026-12-29. Окружение: **WSL2 Debian 13.5 (trixie)**, ядро `Linux 6.18.54.1-microsoft-standard-WSL2 x86_64`, 16 vCPU, 15 GiB RAM, glibc 2.41-12+deb13u4.")
    L.append("")
    L.append("> Это Linux-замеры под WSL2, а не Windows. Все аллокаторы подключались в один и тот же набор бинарников mimalloc-bench через `LD_PRELOAD` (кроме `sys` — системный glibc malloc).")
    L.append("")
    L.append("## Версии и сборка")
    L.append("")
    L.append("| Аллокатор | Версия / источник | Сборка |")
    L.append("|---|---|---|")
    L.append("| `pm` | pmalloc v0.9, POSIX-заголовок `pmalloc_posix.hpp` из `HCPP20334/pmalloc` @ `cfc0475` (свежий, с аудит-фиксами) | LD_PRELOAD-шим `pm-local/pm_allocator.cpp` (C malloc API + C++ new/delete), g++ 14.2 `-std=c++20 -O3 -march=native -fPIC -shared` |")
    L.append("| `je` | jemalloc **5.4.0**, GitHub `jemalloc/jemalloc` @ `7a34f18` (тег из `build-bench-env.sh`) | `./autogen.sh --enable-doc=no --enable-static=no --disable-stats && make` (gcc 14.2, `-O3`) |")
    L.append("| `sn` | snmalloc **0.7.6**, GitHub `microsoft/snmalloc` @ `f126f1c` | clang 19.1.7, CMake Release + Ninja, `-DSNMALLOC_CLEANUP=CXX11_DESTRUCTORS`, `libsnmallocshim.so` |")
    L.append("| `tcg` | Google tcmalloc @ `9bab4db5` (исходники в `sources/tcmalloc`) | Bazel 9.3.1, `-c opt --jobs=8 //tcmalloc:libtcmalloc.so` (цель `cc_binary(linkshared=1)` как в `patches/tcg.patch`) |")
    L.append("| `mi` | mimalloc **2.5.2** (`MI_MALLOC_VERSION 20502`, исходники в `sources/mimalloc`) | CMake Release (`-DMI_INSTALL_TOPLEVEL=OFF`), `libmimalloc.so` |")
    L.append("| `sys` | glibc 2.41 malloc | системная libc, без `LD_PRELOAD` |")
    L.append("")
    L.append("Исходники аллокаторов лежат в `sources/` (`je`, `snmalloc`, `mimalloc`, `tcmalloc`; см. `sources/VERSIONS.txt`), готовые `.so` — в `extern/`, pmalloc-заголовок — в `extern/pm/pmalloc_posix.hpp` (копия `src/pmalloc_posix.hpp` @ `cfc0475`).")
    L.append("")
    L.append("Бинарники бенчмарков: `mimalloc-bench` (`daanx/mimalloc-bench`, depth-1 clone), CMake Release (gcc 14.2). `sh6bench`/`sh8bench` не собраны: исходники с `microquill.com` недоступны из окружения.")
    L.append("")
    L.append("## Методика")
    L.append("")
    L.append("- Запуск: `bench.sh --external=pm-local/allocators.txt -r=3 -n=1 -T=300 je sn tcg mi sys cfrac espresso barnes larson larson-sized alloc-test cscratch cthrash xmalloc-test malloc-large mstress mleak rptest glibc-simple glibc-thread` из `out/bench`.")
    L.append("- 3 полных повтора набора (`-r=3`), в таблицах — **медиана** по 3 замерам (342 строки CSV = 19 тестов × 6 аллокаторов × 3 повтора).")
    L.append("- Время — `elapsed` (секунды), RSS — пиковый `maxrss` из `/usr/bin/time` (КБ / 1024 = МБ).")
    L.append("- `pm/другой` — геометрическое среднее отношений; для времени `> 1` значит pmalloc **медленнее**, для RSS `> 1` — pmalloc потребляет **больше** памяти.")
    L.append("- Сырые результаты: `pm-local/results-final.csv`; сводка: `pm-local/REPORT.md`; анализ: `python3 pm-local/analyze.py pm-local/results-final.csv`; запуск: `bash pm-local/run-bench.sh`.")
    L.append("")
    L.append("## Время выполнения, медиана, с (меньше — лучше)")
    L.append("")
    L.append("| тест | " + " | ".join(allocs) + " |")
    L.append("|---|" + "---:|" * len(allocs))
    for t in tests:
        L.append(f"| {t} | " + " | ".join(f2(med(t, a, "time")) for a in allocs) + " |")
    L.append("")
    L.append("### Отношение времени pm/другой (геом. среднее)")
    L.append("")
    L.append("| сравнение | geomean pm/другой | вывод |")
    L.append("|---|---:|---|")
    for a in allocs:
        if a == "pm":
            continue
        g = math.exp(sum(math.log(med(t, "pm", "time") / med(t, a, "time")) for t in tests) / len(tests))
        verdict = "pmalloc медленнее" if g > 1.0 else "pmalloc быстрее"
        L.append(f"| vs {a} | {g:.3f} | {verdict} (другой/pm = {1/g:.3f}×) |")
    L.append("")
    # excluding outliers
    excl = ["rptestN", "malloc-large"]
    tests2 = [t for t in tests if t not in excl]
    L.append("Без двух выбросов (`rptestN`, `malloc-large`, где pmalloc проваливается из-за крупных блоков/многопоточного rp-паттерна):")
    L.append("")
    L.append("| сравнение | geomean pm/другой (17 тестов) |")
    L.append("|---|---:|")
    for a in allocs:
        if a == "pm":
            continue
        g = math.exp(sum(math.log(med(t, "pm", "time") / med(t, a, "time")) for t in tests2) / len(tests2))
        L.append(f"| vs {a} | {g:.3f} |")
    L.append("")
    L.append("## Пиковый RSS, медиана, МБ (меньше — лучше)")
    L.append("")
    L.append("| тест | " + " | ".join(allocs) + " |")
    L.append("|---|" + "---:|" * len(allocs))
    for t in tests:
        L.append(f"| {t} | " + " | ".join(f"{med(t, a, 'rss') / 1024.0:.1f}" for a in allocs) + " |")
    L.append("")
    L.append("### Отношение RSS pm/другой (геом. среднее)")
    L.append("")
    L.append("| сравнение | geomean pm/другой | вывод |")
    L.append("|---|---:|---|")
    for a in allocs:
        if a == "pm":
            continue
        g = math.exp(sum(math.log(med(t, "pm", "rss") / med(t, a, "rss")) for t in tests) / len(tests))
        verdict = "pmalloc тратит больше" if g > 1.0 else "pmalloc тратит меньше"
        L.append(f"| vs {a} | {g:.3f} | {verdict} |")
    L.append("")
    L.append("## Выводы")
    L.append("")
    L.append("- **pmalloc ≈ jemalloc по времени** в большинстве тестов: геом. среднее `pm/je = 1.125` (jemalloc быстрее на ~12%), но разница почти целиком создана `rptestN` (5.5×) и `malloc-large` (pmalloc здесь даже быстрее jemalloc: 11.27 c против 13.63 c, но в 4–5× медленнее snmalloc/mimalloc/tcmalloc/glibc). Без этих двух тестов `pm/je = 1.043` — pmalloc медленнее лишь на ~4%; по числу побед 7 из 19 тестов за pmalloc (`cfrac`, `larsonN`, `cache-scratch1`, `cache-thrash1`, `xmalloc-testN`, `malloc-large`, `glibc-simple`).")
    L.append("- **pmalloc медленнее snmalloc и mimalloc**: с выбросами `pm/sn = 1.334`, `pm/mi = 1.355`; без `rptestN`/`malloc-large` — `pm/sn = 1.141`, `pm/mi = 1.149` (~14–15% медленнее). У snmalloc pmalloc не выигрывает ни одного теста (0/19), у mimalloc — только `cache-thrash1` (0.80 vs 0.81, в пределах шума). Основные просадки: `rptestN` (1.41 c против 0.22–0.26 у je/sn/mi), `malloc-large` (11.27 c против 2.2–2.8), `mstressN` (1.77 c против 0.82–0.85 у sn/mi, 1.19 у je), `larsonN`/`larsonN-sized` (3.54–3.61 против 2.82–2.88 у mimalloc).")
    L.append("- **pmalloc быстрее glibc**: по всем 19 тестам `pm/sys = 0.960` (~4%), без выбросов — `0.840` (~16%); 11 побед из 19 (`cfrac`, `espresso`, `barnes`, `larsonN`, `larsonN-sized`, `alloc-testN`, `cache-scratchN`, `cache-thrash1`, `xmalloc-testN`, `glibc-simple`, `glibc-thread`). Проигрывает `malloc-large` (11.27 vs 2.62), `rptestN` (1.41 vs 0.68), `mstressN` (1.77 vs 1.09), `alloc-test1` (3.37 vs 3.20), `mleak100` (2.21 vs 2.10).")
    L.append("- **Причина `malloc-large`**: pmalloc почти не кэширует крупные блоки (`kLargeCacheMax = 64 MiB`, `kLargePerBucket = 8`, `kLargeBucketBudget = 4 MiB`), блоки 5–25 MiB каждый раз `mmap`/`munmap` + page faults: 5.95M page-faults у `pm` против 0.11M у `mi`, 0.17M у `sn`, 0.51M у `sys` (и 7.52M у je). Jemalloc ведёт себя так же плохо (7.5M page-faults), mimalloc/snmalloc/tcmalloc переиспользуют память.")
    L.append("- **`rptestN`**: 1.41 c против 0.22–0.29 у je/sn/tcg/mi — разница в пользовательском и системном CPU (3.16 c user + 1.82 c sys у pm против 1.19 + 0.95 у je), не в page-faults (50k у pm vs 50k у je). Похоже на дорогой многопоточный путь free/refill в pmalloc (remote free / поиск сегмента), а не на шим.")
    L.append("- **RSS**: pmalloc в среднем на 8% больше jemalloc и на 18% больше snmalloc, но почти вдвое меньше mimalloc (`pm/mi = 0.550` — у mimalloc большие резервы) и в 1.55× больше glibc. Главные отличия: `larsonN`/`larsonN-sized` — 310–312 МБ у pmalloc против 136–142 у je, 194–212 у sn, 169–176 у mi и 74–75 у tcmalloc; `mstressN` — наоборот, минимум у pmalloc (236 МБ); `malloc-large` — 454 МБ (у sn/tcg/mi/sys 522–649).")
    L.append("- **Google tcmalloc (`tcg`)** в этой сборке (Bazel `-c opt`, `linkshared=1`, HEAD `9bab4db`) аномально медленный на ряде тестов: `xmalloc-testN` 13.30 c (sys 52.7 c CPU), `cache-thrashN` 2.49 c, `cache-scratchN` 2.68 c, `glibc-simple` 4.12 c, `glibc-thread` 1.87 c, `larsonN` 5.51 c. Это не gperftools, а свежий Google tcmalloc из локальной папки; его числа приведены как есть, но к ним стоит относиться осторожно — не проверялось, насколько конфигурация `linkshared=1` и WSL2 (rseq/CPU-кэши) соответствуют штатной сборке tcmalloc.")
    L.append("- **Ограничения**: WSL2 (не Windows), 3 повтора, один прогон подряд без pinning CPU/изоляции; `sh6bench`/`sh8bench` отсутствуют; pmalloc подключён через шим, который экспортирует также C++ `new/delete` (иначе тесты на C++ не задействовали бы pmalloc); в `pm-local/results-final.csv` сохранены все сырые строки.")
    L.append("")

    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(L))
    print("wrote", OUT)
    # console extras for chat
    print("\nOUTLIER-FREE GEOMEANS (time pm/other):")
    for a in allocs:
        if a == "pm":
            continue
        g = math.exp(sum(math.log(med(t, "pm", "time") / med(t, a, "time")) for t in tests2) / len(tests2))
        print(f"  vs {a:4s}: {g:.3f}")
    print("\nWINS/LOSSES pm time vs each allocator:")
    for a in allocs:
        if a == "pm":
            continue
        wins = [t for t in tests if med(t, "pm", "time") < med(t, a, "time")]
        losses = [t for t in tests if med(t, "pm", "time") >= med(t, a, "time")]
        print(f"  vs {a:4s}: wins {len(wins)} {wins}")
        print(f"           losses {len(losses)} {losses}")

if __name__ == "__main__":
    main()
