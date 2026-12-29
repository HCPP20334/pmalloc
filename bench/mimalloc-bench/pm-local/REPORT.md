# pmalloc vs jemalloc / snmalloc / tcmalloc / mimalloc / glibc — mimalloc-bench

Дата: 2026-12-29. Окружение: **WSL2 Debian 13.5 (trixie)**, ядро `Linux 6.18.54.1-microsoft-standard-WSL2 x86_64`, 16 vCPU, 15 GiB RAM, glibc 2.41-12+deb13u4.

> Это Linux-замеры под WSL2, а не Windows. Все аллокаторы подключались в один и тот же набор бинарников mimalloc-bench через `LD_PRELOAD` (кроме `sys` — системный glibc malloc).

## Версии и сборка

| Аллокатор | Версия / источник | Сборка |
|---|---|---|
| `pm` | pmalloc v0.9, POSIX-заголовок `pmalloc_posix.hpp` из `HCPP20334/pmalloc` @ `cfc0475` (свежий, с аудит-фиксами) | LD_PRELOAD-шим `pm-local/pm_allocator.cpp` (C malloc API + C++ new/delete), g++ 14.2 `-std=c++20 -O3 -march=native -fPIC -shared` |
| `je` | jemalloc **5.4.0**, GitHub `jemalloc/jemalloc` @ `7a34f18` (тег из `build-bench-env.sh`) | `./autogen.sh --enable-doc=no --enable-static=no --disable-stats && make` (gcc 14.2, `-O3`) |
| `sn` | snmalloc **0.7.6**, GitHub `microsoft/snmalloc` @ `f126f1c` | clang 19.1.7, CMake Release + Ninja, `-DSNMALLOC_CLEANUP=CXX11_DESTRUCTORS`, `libsnmallocshim.so` |
| `tcg` | Google tcmalloc @ `9bab4db5` (исходники в `sources/tcmalloc`) | Bazel 9.3.1, `-c opt --jobs=8 //tcmalloc:libtcmalloc.so` (цель `cc_binary(linkshared=1)` как в `patches/tcg.patch`) |
| `mi` | mimalloc **2.5.2** (`MI_MALLOC_VERSION 20502`, исходники в `sources/mimalloc`) | CMake Release (`-DMI_INSTALL_TOPLEVEL=OFF`), `libmimalloc.so` |
| `sys` | glibc 2.41 malloc | системная libc, без `LD_PRELOAD` |

Исходники аллокаторов лежат в `sources/` (`je`, `snmalloc`, `mimalloc`, `tcmalloc`; см. `sources/VERSIONS.txt`), готовые `.so` — в `extern/`, pmalloc-заголовок — в `extern/pm/pmalloc_posix.hpp` (копия `src/pmalloc_posix.hpp` @ `cfc0475`).

Бинарники бенчмарков: `mimalloc-bench` (`daanx/mimalloc-bench`, depth-1 clone), CMake Release (gcc 14.2). `sh6bench`/`sh8bench` не собраны: исходники с `microquill.com` недоступны из окружения.

## Методика

- Запуск: `bench.sh --external=pm-local/allocators.txt -r=3 -n=1 -T=300 je sn tcg mi sys cfrac espresso barnes larson larson-sized alloc-test cscratch cthrash xmalloc-test malloc-large mstress mleak rptest glibc-simple glibc-thread` из `out/bench`.
- 3 полных повтора набора (`-r=3`), в таблицах — **медиана** по 3 замерам (342 строки CSV = 19 тестов × 6 аллокаторов × 3 повтора).
- Время — `elapsed` (секунды), RSS — пиковый `maxrss` из `/usr/bin/time` (КБ / 1024 = МБ).
- `pm/другой` — геометрическое среднее отношений; для времени `> 1` значит pmalloc **медленнее**, для RSS `> 1` — pmalloc потребляет **больше** памяти.
- Сырые результаты: `pm-local/results-final.csv`; сводка: `pm-local/REPORT.md`; анализ: `python3 pm-local/analyze.py pm-local/results-final.csv`; запуск: `bash pm-local/run-bench.sh`.

## Время выполнения, медиана, с (меньше — лучше)

| тест | pm | je | sn | tcg | mi | sys |
|---|---:|---:|---:|---:|---:|---:|
| cfrac | 3.49 | 3.54 | 3.35 | 4.98 | 3.33 | 3.59 |
| espresso | 3.71 | 3.67 | 3.51 | 4.18 | 3.57 | 4.06 |
| barnes | 2.78 | 2.78 | 2.74 | 2.81 | 2.71 | 2.82 |
| larsonN | 3.61 | 3.87 | 3.38 | 5.51 | 2.88 | 4.25 |
| larsonN-sized | 3.54 | 3.50 | 3.33 | 5.19 | 2.82 | 4.21 |
| alloc-test1 | 3.37 | 2.59 | 2.63 | 3.20 | 2.58 | 3.20 |
| alloc-testN | 3.44 | 3.19 | 3.16 | 4.40 | 3.34 | 4.04 |
| cache-scratch1 | 0.89 | 0.91 | 0.89 | 0.90 | 0.89 | 0.88 |
| cache-scratchN | 0.14 | 0.13 | 0.14 | 2.68 | 0.13 | 0.54 |
| cache-thrash1 | 0.80 | 0.82 | 0.80 | 0.82 | 0.81 | 0.81 |
| cache-thrashN | 0.12 | 0.11 | 0.12 | 2.49 | 0.12 | 0.12 |
| xmalloc-testN | 0.24 | 0.28 | 0.18 | 13.30 | 0.21 | 0.82 |
| malloc-large | 11.27 | 13.63 | 2.83 | 3.23 | 2.21 | 2.62 |
| mstressN | 1.77 | 1.19 | 0.85 | 0.80 | 0.82 | 1.09 |
| mleak10 | 0.22 | 0.22 | 0.21 | 0.23 | 0.21 | 0.21 |
| mleak100 | 2.21 | 2.13 | 2.06 | 2.13 | 1.98 | 2.10 |
| rptestN | 1.41 | 0.26 | 0.22 | 0.29 | 0.24 | 0.68 |
| glibc-simple | 2.04 | 2.11 | 1.50 | 4.12 | 1.65 | 2.58 |
| glibc-thread | 0.99 | 0.89 | 0.79 | 1.87 | 0.84 | 1.16 |

### Отношение времени pm/другой (геом. среднее)

| сравнение | geomean pm/другой | вывод |
|---|---:|---|
| vs je | 1.125 | pmalloc медленнее (другой/pm = 0.889×) |
| vs sn | 1.334 | pmalloc медленнее (другой/pm = 0.750×) |
| vs tcg | 0.615 | pmalloc быстрее (другой/pm = 1.627×) |
| vs mi | 1.355 | pmalloc медленнее (другой/pm = 0.738×) |
| vs sys | 0.960 | pmalloc быстрее (другой/pm = 1.042×) |

Без двух выбросов (`rptestN`, `malloc-large`, где pmalloc проваливается из-за крупных блоков/многопоточного rp-паттерна):

| сравнение | geomean pm/другой (17 тестов) |
|---|---:|
| vs je | 1.043 |
| vs sn | 1.141 |
| vs tcg | 0.491 |
| vs mi | 1.149 |
| vs sys | 0.840 |

## Пиковый RSS, медиана, МБ (меньше — лучше)

| тест | pm | je | sn | tcg | mi | sys |
|---|---:|---:|---:|---:|---:|---:|
| cfrac | 4.9 | 5.2 | 3.2 | 6.8 | 4.3 | 3.0 |
| espresso | 7.2 | 5.7 | 4.2 | 7.4 | 10.0 | 2.5 |
| barnes | 58.8 | 59.4 | 57.9 | 61.2 | 64.4 | 56.7 |
| larsonN | 312.5 | 136.1 | 194.4 | 74.2 | 169.0 | 129.8 |
| larsonN-sized | 309.2 | 142.3 | 212.3 | 74.9 | 176.2 | 130.1 |
| alloc-test1 | 13.7 | 12.6 | 13.6 | 14.6 | 15.8 | 13.9 |
| alloc-testN | 20.7 | 16.2 | 16.2 | 16.5 | 38.1 | 16.3 |
| cache-scratch1 | 4.4 | 4.7 | 3.9 | 6.3 | 8.0 | 3.6 |
| cache-scratchN | 4.4 | 5.7 | 3.8 | 6.3 | 38.1 | 3.7 |
| cache-thrash1 | 4.5 | 4.7 | 3.9 | 6.5 | 8.0 | 3.7 |
| cache-thrashN | 4.4 | 5.6 | 3.9 | 6.3 | 38.1 | 3.6 |
| xmalloc-testN | 139.7 | 119.0 | 103.3 | 42.7 | 130.1 | 70.0 |
| malloc-large | 453.5 | 428.6 | 648.6 | 578.5 | 559.3 | 521.9 |
| mstressN | 236.5 | 277.9 | 441.3 | 343.9 | 490.0 | 469.8 |
| mleak10 | 4.5 | 4.7 | 2.9 | 6.4 | 14.0 | 1.9 |
| mleak100 | 4.4 | 4.8 | 2.9 | 6.4 | 24.0 | 2.0 |
| rptestN | 108.1 | 105.6 | 108.3 | 80.2 | 141.4 | 64.7 |
| glibc-simple | 4.4 | 4.7 | 2.8 | 6.4 | 5.7 | 1.9 |
| glibc-thread | 11.5 | 10.4 | 13.2 | 9.6 | 68.2 | 3.9 |

### Отношение RSS pm/другой (геом. среднее)

| сравнение | geomean pm/другой | вывод |
|---|---:|---|
| vs je | 1.079 | pmalloc тратит больше |
| vs sn | 1.179 | pmalloc тратит больше |
| vs tcg | 1.061 | pmalloc тратит больше |
| vs mi | 0.550 | pmalloc тратит меньше |
| vs sys | 1.549 | pmalloc тратит больше |

## Выводы

- **pmalloc ≈ jemalloc по времени** в большинстве тестов: геом. среднее `pm/je = 1.125` (jemalloc быстрее на ~12%), но разница почти целиком создана `rptestN` (5.5×) и `malloc-large` (pmalloc здесь даже быстрее jemalloc: 11.27 c против 13.63 c, но в 4–5× медленнее snmalloc/mimalloc/tcmalloc/glibc). Без этих двух тестов `pm/je = 1.043` — pmalloc медленнее лишь на ~4%; по числу побед 7 из 19 тестов за pmalloc (`cfrac`, `larsonN`, `cache-scratch1`, `cache-thrash1`, `xmalloc-testN`, `malloc-large`, `glibc-simple`).
- **pmalloc медленнее snmalloc и mimalloc**: с выбросами `pm/sn = 1.334`, `pm/mi = 1.355`; без `rptestN`/`malloc-large` — `pm/sn = 1.141`, `pm/mi = 1.149` (~14–15% медленнее). У snmalloc pmalloc не выигрывает ни одного теста (0/19), у mimalloc — только `cache-thrash1` (0.80 vs 0.81, в пределах шума). Основные просадки: `rptestN` (1.41 c против 0.22–0.26 у je/sn/mi), `malloc-large` (11.27 c против 2.2–2.8), `mstressN` (1.77 c против 0.82–0.85 у sn/mi, 1.19 у je), `larsonN`/`larsonN-sized` (3.54–3.61 против 2.82–2.88 у mimalloc).
- **pmalloc быстрее glibc**: по всем 19 тестам `pm/sys = 0.960` (~4%), без выбросов — `0.840` (~16%); 11 побед из 19 (`cfrac`, `espresso`, `barnes`, `larsonN`, `larsonN-sized`, `alloc-testN`, `cache-scratchN`, `cache-thrash1`, `xmalloc-testN`, `glibc-simple`, `glibc-thread`). Проигрывает `malloc-large` (11.27 vs 2.62), `rptestN` (1.41 vs 0.68), `mstressN` (1.77 vs 1.09), `alloc-test1` (3.37 vs 3.20), `mleak100` (2.21 vs 2.10).
- **Причина `malloc-large`**: pmalloc почти не кэширует крупные блоки (`kLargeCacheMax = 64 MiB`, `kLargePerBucket = 8`, `kLargeBucketBudget = 4 MiB`), блоки 5–25 MiB каждый раз `mmap`/`munmap` + page faults: 5.95M page-faults у `pm` против 0.11M у `mi`, 0.17M у `sn`, 0.51M у `sys` (и 7.52M у je). Jemalloc ведёт себя так же плохо (7.5M page-faults), mimalloc/snmalloc/tcmalloc переиспользуют память.
- **`rptestN`**: 1.41 c против 0.22–0.29 у je/sn/tcg/mi — разница в пользовательском и системном CPU (3.16 c user + 1.82 c sys у pm против 1.19 + 0.95 у je), не в page-faults (50k у pm vs 50k у je). Похоже на дорогой многопоточный путь free/refill в pmalloc (remote free / поиск сегмента), а не на шим.
- **RSS**: pmalloc в среднем на 8% больше jemalloc и на 18% больше snmalloc, но почти вдвое меньше mimalloc (`pm/mi = 0.550` — у mimalloc большие резервы) и в 1.55× больше glibc. Главные отличия: `larsonN`/`larsonN-sized` — 310–312 МБ у pmalloc против 136–142 у je, 194–212 у sn, 169–176 у mi и 74–75 у tcmalloc; `mstressN` — наоборот, минимум у pmalloc (236 МБ); `malloc-large` — 454 МБ (у sn/tcg/mi/sys 522–649).
- **Google tcmalloc (`tcg`)** в этой сборке (Bazel `-c opt`, `linkshared=1`, HEAD `9bab4db`) аномально медленный на ряде тестов: `xmalloc-testN` 13.30 c (sys 52.7 c CPU), `cache-thrashN` 2.49 c, `cache-scratchN` 2.68 c, `glibc-simple` 4.12 c, `glibc-thread` 1.87 c, `larsonN` 5.51 c. Это не gperftools, а свежий Google tcmalloc из локальной папки; его числа приведены как есть, но к ним стоит относиться осторожно — не проверялось, насколько конфигурация `linkshared=1` и WSL2 (rseq/CPU-кэши) соответствуют штатной сборке tcmalloc.
- **Ограничения**: WSL2 (не Windows), 3 повтора, один прогон подряд без pinning CPU/изоляции; `sh6bench`/`sh8bench` отсутствуют; pmalloc подключён через шим, который экспортирует также C++ `new/delete` (иначе тесты на C++ не задействовали бы pmalloc); в `pm-local/results-final.csv` сохранены все сырые строки.
