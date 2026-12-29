# pmalloc × mimalloc-bench

Самодостаточный набор для сравнения **pmalloc** с jemalloc, snmalloc, Google tcmalloc, mimalloc и системным glibc через [mimalloc-bench](https://github.com/daanx/mimalloc-bench).

Папка лежит в репозитории pmalloc как `bench/mimalloc-bench/` и содержит всё необходимое для прогона у себя:

- `bench.sh`, `bench/`, `patches/`, `scripts/`, `doc/` — сам mimalloc-bench (`daanx/mimalloc-bench`), апстрим-документация в `README.mimalloc-bench.md`;
- `pm-local/` — LD_PRELOAD-шим pmalloc (`pm_allocator.cpp`), скрипты сборки/запуска/анализа, результаты и отчёт;
- `extern/` — готовые Linux x86_64 библиотеки аллокаторов и заголовок pmalloc:
  - `extern/pm/pmalloc_posix.hpp` — копия `src/pmalloc_posix.hpp` @ `cfc0475` (v0.9, с аудит-фиксами);
  - `extern/je/lib/libjemalloc.so` — jemalloc 5.4.0;
  - `extern/sn/release/libsnmallocshim.so` — snmalloc 0.7.6 (LD_PRELOAD-шим);
  - `extern/tcg/bazel-bin/tcmalloc/libtcmalloc.so` — Google tcmalloc @ `9bab4db5`;
  - `extern/mi/out/release/libmimalloc.so` — mimalloc 2.5.2;
  - `pm-local/libpmalloc.so` — шим pmalloc (собран из свежего `src/pmalloc_posix.hpp`);
- `sources/` — исходники всех четырёх сторонних аллокаторов (`je`, `snmalloc`, `mimalloc`, `tcmalloc`), версии/коммиты в `sources/VERSIONS.txt` (лицензии — в самих папках);
- `out/bench/` — собранные бинарники тестов mimalloc-bench (Debian 13, glibc 2.41).

## Быстрый запуск (готовые бинарники)

Требуется Linux x86_64 (проверено на WSL2 Debian 13.5, glibc 2.41, 16 vCPU). Готовые `.so` и бинарники собраны под glibc 2.41 — на системе со старой glibc их нужно пересобрать (см. ниже).

```bash
cd bench/mimalloc-bench

# 1) быстрый smoke-тест, что pmalloc подхватывается
LD_PRELOAD=$PWD/pm-local/libpmalloc.so ./out/bench/alloc-test 1

# 2) полный прогон: 19 тестов × (pm + je + sn + tcg + mi + sys),
#    3 повтора всего набора, медианы; результаты -> pm-local/results-final.csv
REPS=3 TAG=final bash pm-local/run-bench.sh

# быстрый вариант
REPS=1 TAG=quick TESTS="cfrac alloc-test" ALLOCS="je sn sys" bash pm-local/run-bench.sh

# 3) таблицы/сводка
python3 pm-local/analyze.py pm-local/results-final.csv
```

`run-bench.sh` сам добавляет `pm` как external-аллокатор (`pm-local/libpmalloc.so`), а встроенные имена аллокаторов передаёт в `bench.sh`: `je`, `sn`, `tcg` (Google tcmalloc), `mi`, `sys` (glibc). Список тестов по умолчанию: `cfrac espresso barnes larson larson-sized alloc-test cscratch cthrash xmalloc-test malloc-large mstress mleak rptest glibc-simple glibc-thread` (в CSV даёт 19 строк-тестов: `larsonN`, `larsonN-sized`, `alloc-test1`, `alloc-testN`, `cache-scratch1/N`, `cache-thrash1/N`, `mstressN`, `mleak10/100`, `rptestN`, `glibc-*`).

## Пересборка из исходников

Нужны: `g++` с C++20, `cmake`, `ninja-build`, `autoconf`/`automake`/`libtool`, `clang` (для snmalloc; можно и gcc), `python3`, `curl`, `time` (GNU time). Для tcmalloc — Bazel 9.3.1 (скрипт сам скачает бинарник в `.build/bin/bazel`) и доступ в интернет для загрузки зависимостей BCR либо готовый кэш Bazel.

```bash
cd bench/mimalloc-bench

bash pm-local/build-pm.sh       # libpmalloc.so + sanity-тест шима (shim_test)
bash pm-local/build-bench.sh    # бинарники в out/bench (sh6/sh8bench пропускаются без исходников microquill)
bash pm-local/build-je.sh       # extern/je/lib/libjemalloc.so
bash pm-local/build-sn.sh       # extern/sn/release/libsnmallocshim.so
bash pm-local/build-mi.sh       # extern/mi/out/release/libmimalloc.so
bash pm-local/build-tc.sh       # extern/tcg/bazel-bin/tcmalloc/libtcmalloc.so

# или всё сразу:
bash pm-local/build-all.sh              # pm + bench + je + sn + mi + tcg
bash pm-local/build-all.sh --skip-tc    # без tcmalloc
bash pm-local/build-all.sh --pm-only    # только шим pmalloc
```

Полезные переменные:

- `BUILD=/tmp/pmbench-build` — куда складывать промежуточные файлы (по умолчанию `<mimalloc-bench>/.build`, игнорируется git);
- `TC_PROXY=http://host:port` — http(s)-прокси для Bazel (если прямой доступ к `bcr.bazel.build`/GitHub из WSL/контейнера недоступен);
- `TC_JOBS=8`, `BAZEL_VERSION=9.3.1`, `BAZEL=/path/to/bazel`.

`build-pm.sh` при сборке внутри репозитория берёт заголовок `src/pmalloc_posix.hpp` из корня pmalloc (путь `../../src/`), а вне репозитория — копию из `extern/pm/pmalloc_posix.hpp`. При обновлении pmalloc пересоберите шим: `bash pm-local/build-pm.sh`.

## Как подключён pmalloc

`pm-local/pm_allocator.cpp` — LD_PRELOAD-библиотека, экспортирующая C API (`malloc`, `calloc`, `realloc`, `reallocarray`, `free`, `posix_memalign`, `aligned_alloc`, `memalign`, `valloc`, `pvalloc`, `malloc_usable_size`, `malloc_trim`, `malloc_stats`) и C++ глобальные `operator new/delete` (обычные, nothrow, aligned, sized) поверх `pmalloc::pm_malloc*`/`pm_free`/`pm_calloc`/`pm_realloc`/`pm_usable_size`. C++ new/delete нужны, потому что значительная часть тестов mimalloc-bench написана на C++ и иначе не задействовала бы pmalloc.

Ограничения шима: `alignment > 64` уходит в `large_alloc` (как в самом pmalloc), `pm_malloc_aligned` не поддерживает alignment ≥ 65536; `malloc_trim` вызывает `pm_collect()`, `malloc_stats()` — пустой.

## Результаты

Полный отчёт: [`pm-local/REPORT.md`](pm-local/REPORT.md), сырые данные: [`pm-local/results-final.csv`](pm-local/results-final.csv) (342 строки = 19 тестов × 6 аллокаторов × 3 повтора, медианы), валидационный прогон: [`pm-local/results-valid1.csv`](pm-local/results-valid1.csv), лог финального прогона: [`pm-local/run-final.log`](pm-local/run-final.log).

Кратко (WSL2 Debian 13.5, 16 vCPU, 15 ГиБ, Linux 6.18.54.1-WSL2, 2026-12-29; **это Linux-замеры, не Windows**):

- **pmalloc ≈ jemalloc**: `pm/je = 1.125` по времени (геом. среднее, >1 = pm медленнее); без выбросов `rptestN` и `malloc-large` — `1.043` (7 побед из 19 тестов).
- **pmalloc медленнее snmalloc/mimalloc**: `pm/sn = 1.334`, `pm/mi = 1.355`; без выбросов — `1.141` и `1.149`.
- **pmalloc быстрее glibc**: `pm/sys = 0.960` (без выбросов `0.840`, 11 побед из 19).
- **`malloc-large`** (5–25 МиБ × 2000): pmalloc 11.27 с, jemalloc 13.63 с, sn 2.83, mi 2.21, sys 2.62; page-faults: pm 5.95M, je 7.52M против mi 0.11M, sn 0.17M, sys 0.51M — pmalloc почти не кэширует крупные блоки (`kLargeCacheMax=64 MiB`, `kLargePerBucket=8`, `kLargeBucketBudget=4 MiB`).
- **`rptestN`**: pm 1.41 с против 0.22–0.29 у je/sn/tcg/mi (разница в CPU, не в page-faults).
- **RSS**: pmalloc на 8% больше jemalloc, на 18% больше snmalloc, в 1.8 раза меньше mimalloc (`pm/mi = 0.550`) и в 1.55 раза больше glibc; основной перерасход — `larsonN`/`larsonN-sized` (312/309 МБ против 136/142 у je).
- **Google tcmalloc (`tcg`)** из `sources/tcmalloc` (Bazel `-c opt`, `linkshared=1`) аномально медленный на `xmalloc-testN` (13.30 с), `cache-thrashN` (2.49 с), `cache-scratchN` (2.68 с), `glibc-simple` (4.12 с), `glibc-thread` (1.87 с), `larsonN` (5.51 с); числа приведены как есть, к ним стоит относиться осторожно (не проверялось соответствие `linkshared=1` и WSL2 штатной конфигурации tcmalloc).
- **Ограничения**: WSL2, а не Windows; 3 повтора без CPU pinning; `sh6bench`/`sh8bench` не собраны (microquill.com недоступен); pmalloc подключён через шим.

## Версии

| Аллокатор | Версия / источник | Где в папке |
|---|---|---|
| pmalloc | v0.9, `src/pmalloc_posix.hpp` @ `cfc0475` | шим `pm-local/libpmalloc.so`, заголовок `extern/pm/pmalloc_posix.hpp` |
| jemalloc | 5.4.0 (`7a34f18`) | `extern/je/lib/libjemalloc.so`, исходники `sources/je/` |
| snmalloc | 0.7.6 (`f126f1c`) | `extern/sn/release/libsnmallocshim.so`, исходники `sources/snmalloc/` |
| Google tcmalloc | `9bab4db5` | `extern/tcg/bazel-bin/tcmalloc/libtcmalloc.so`, исходники `sources/tcmalloc/` |
| mimalloc | 2.5.2 (`MI_MALLOC_VERSION 20502`) | `extern/mi/out/release/libmimalloc.so`, исходники `sources/mimalloc/` |
| glibc | 2.41-12+deb13u4 (системная) | `sys` в `run-bench.sh` |

## Лицензии и атрибуция

- `mimalloc-bench` — © Daan Leijen и соавторы, лицензия в `LICENSE`; апстрим-README в `README.mimalloc-bench.md`.
- Исходники аллокаторов в `sources/` распространяются под их собственными лицензиями (см. `LICENSE` в каждой папке); коммиты и источники — в `sources/VERSIONS.txt`.
- Скрипты и шим в `pm-local/` — часть репозитория pmalloc.
