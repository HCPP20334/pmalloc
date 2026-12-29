<div align="center">

# ⚡ (`pmalloc`)

**Быстрый header-only аллокатор и safe API для C++**<br>
*Fast header-only allocator and safe API for C++*

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)
![Header-only](https://img.shields.io/badge/header--only-yes-2ea44f?style=for-the-badge)
![Build](https://img.shields.io/badge/build-0.60-orange?style=for-the-badge)

![Windows](https://img.shields.io/badge/Windows-0078D6?style=flat-square&logo=windows&logoColor=white)
![Linux](https://img.shields.io/badge/Linux-333333?style=flat-square&logo=linux&logoColor=white)
![MSVC](https://img.shields.io/badge/MSVC-5C2D91?style=flat-square)
![clang-cl](https://img.shields.io/badge/clang--cl-262D3A?style=flat-square&logo=llvm&logoColor=white)
![GCC](https://img.shields.io/badge/GCC-A42E2B?style=flat-square&logo=gnu&logoColor=white)

### 📖 [Документация на русском](README_RUS.md) &nbsp;•&nbsp; [Documentation in English](README_EN.md)


[🛡️ Safe API: типы и контракт](#safe-api)

</div>

---

| | Модуль / Module | Что внутри / What's inside |
|---|---|---|
| 🧠 | `pmalloc` | `pm_malloc`, `pm_free`, `pm_realloc`, `pm_calloc` |
| 🛡️ | Safe API | `type<T>`, `vec`, `arr`, `pptr` |
| 🧵 | `str::string` | SSO, SIMD search |
| 🚀 | `pmalloc::job` | thread pool, `parallel_for` |
| 🎯 | `pmalloc::x3d` | cache locality tuning |

---

## 📊 Real-world: jrsonnet

Среднее время, меньше — лучше. *Mean wall time, lower is better.*

| Скрипт / Script | 🥇 pmalloc | mimalloc | system |
|---|---|---|---|
| strings | **496.2 ms** | 544.9 ms (+9.8%) | 823.0 ms (+65.9%) |
| objects | **217.0 ms** | 231.4 ms (+6.6%) | 348.3 ms (+60.5%) |
| recursion | **134.7 ms** | 141.3 ms (+4.9%) | 229.9 ms (+70.7%) |
| manifest | **457.1 ms** | 581.4 ms (+27.2%) | 896.3 ms (+96.1%) |
| graalvm | **92.4 ms** | 99.1 ms (+7.3%) | 132.1 ms (+43.0%) |

<sub>Windows, hyperfine, 3 warmup, 30 runs (graalvm: 50). Проценты: насколько дольше, чем pmalloc.</sub>

### mimalloc-bench (Linux / WSL2, 19 тестов × 6 аллокаторов)

Подробности, сырые данные и скрипты — в [`bench/mimalloc-bench/`](bench/mimalloc-bench/README.md), отчёт — [`bench/mimalloc-bench/pm-local/REPORT.md`](bench/mimalloc-bench/pm-local/REPORT.md).

| Сравнение (геом. среднее, медианы 3 повторов) | Время, pm/other (<1 — pm быстрее) | RSS, pm/other (<1 — pm экономнее) |
|---|---|---|
| pmalloc / jemalloc 5.4.0 | 1.125 | 1.079 |
| pmalloc / snmalloc 0.7.6 | 1.334 | 1.179 |
| pmalloc / mimalloc 2.5.2 | 1.355 | **0.550** |
| pmalloc / glibc 2.41 | **0.960** | 1.549 |
| pmalloc / Google tcmalloc `9bab4db5` | 0.615* | 1.061 |

<sub>* tcmalloc аномально медленный на `xmalloc-testN`, `cache-thrashN`, `cache-scratchN`, `glibc-*`, `larsonN`; см. оговорку в отчёте. Замеры сделаны в WSL2 (Debian 13.5, Linux), не на Windows. `pm` подключён через LD_PRELOAD-шим `bench/mimalloc-bench/pm-local/`.</sub>

---

<a id="safe-api"></a>

## 🛡️ Safe API PahomAlloc: типы и контракт

| Знак | Что значит |
|---|---|
| ✅ | **Ловится.** Программа печатает диагностику и делает `abort` (не исключение). |
| ⚠️ | **Не ловится.** Код собирается и выполняется, проверки нет. |
| ⛔ | **Нарушение контракта.** UB, гонка или зависание. |

Safe API защищает, пока вы работаете через его методы. Сырой указатель или ссылка, вынутые наружу, живут по обычным правилам C++.

---

### `pmalloc::type<T>`: число с проверками

```cpp
using namespace pmalloc::literals;

pmalloc::type<int> a{5};     // только явно
auto b = a + 10_i32;
int raw = b.get();           // копия значения

// Не компилируется:
// pmalloc::type<int> c = 5;
// a + 1;
// a + 1_i64;
// pmalloc::type<int> d{5u};
```

`T` должен быть тривиально копируемым. Значение по умолчанию: ноль.

| | Что происходит |
|---|---|
| ✅ | Переполнение в `+ - * / %`, составных присваиваниях, `++ --`, унарном минусе |
| ✅ | Деление и остаток от деления на ноль, `MIN / -1`, `MIN % -1` |
| ✅ | Переполнение беззнаковых (в обычном C++ это легальный перенос, здесь `abort`) |
| ⚠️ | Запись в `.val` |
| ⚠️ | Операции через `safe()`: это `std::atomic_ref<T>` **без проверки переполнения** |
| ⛔ | Одновременные чтение и запись из разных потоков без `safe()` или мьютекса |

**Подводные камни**

- `type<float>` и `type<double>` умеют только хранить и сравнивать. Арифметики у них нет.
- Битовых операций и сдвигов нет.
- «safe» в названии `safe()` означает атомарность, а не проверки.

#### Литералы

`_i8 _u8 _i16 _u16 _i32 _u32 _i64 _u64` и `_f32 _d`.

- Только десятичные: без `0x`, `0b` и `'`.
- `_f32` и `_d` требуют точку: `1.0_f32`.
- Минимум знакового типа суффиксом не записать: `pmalloc::type<int>{INT_MIN}`.
- ✅ Число, не помещающееся в 64 бита, — ошибка компиляции: `99999999999999999999_u64` не компилируется.

---

### `pmalloc::arr<T, N>`: массив фиксированного размера

```cpp
pmalloc::arr<int, 8> a;      // элементы обнулены
a[0] = 1;
for (int &x : a) x += 1;
```

| | Что происходит |
|---|---|
| ✅ | `a[i]` при `i >= N`, в том числе отрицательный индекс |
| ⚠️ | `data()`, `begin()`, `end()`, поле `arr`, сохранённая `int&` |
| ⛔ | Ссылка или указатель на элемент после конца жизни массива |

Выровнен на 64 байта, элементы лежат внутри объекта. Большой `N` на стеке переполнит стек.

---

### `pmalloc::vec<T>`: динамический массив

```cpp
pmalloc::vec<pmalloc::type<int>> v;
v.push(10_i32);
v.emplace_back(20);

auto r = v.reference(0);     // проверяемая ссылка
r.get() += 1_i32;

if (v.valid(r)) { /* можно читать без риска abort */ }
```

До 32 элементов хранятся внутри объекта (SBO), дальше в куче. `T` должен перемещаться. Если памяти нет, `abort`.

#### Когда `ref` становится недействительной

| Операция | `ref` после неё |
|---|---|
| `reserve` с ростом, `push`/`emplace_back` с ростом | ✅ `abort` при `get()` |
| `erase` (если удалено хоть что-то), `clear`, `reset` | ✅ `abort` |
| копирующее и перемещающее присваивание (для обоих векторов) | ✅ `abort` |
| `push` без роста | действует, это нормально |
| `pop_back` | ✅ `abort`, даже если размер потом снова вырос |
| `pop_back`, затем `push` | ✅ `abort` (`pop_back` увеличивает поколение) |
| уничтожение вектора | ⛔ проверка читает мёртвый объект; обычно `abort`, но не гарантированно |

#### Остальное

| | Что происходит |
|---|---|
| ✅ | `v[i]` при `i >= size()`, `front`/`back`/`pop_back` на пустом, `erase` за границей |
| ⚠️ | `T&` из `v[i]`, `front`, `back`, `emplace_back` после роста вектора |
| ⚠️ | `data()` и итераторы. `push` внутри range-for по тому же вектору делает их висячими |
| ⛔ | Прямая запись в поля `ptr`, `m_len`, `m_capacity`, `m_gen` (они открыты) |
| ⛔ | Изменение вектора из одного потока, пока другой его читает |

`reference(i)` проверяет индекс сразу: `i >= size()` — `abort`. Проверка поколения происходит в `get()`.

---

### `pptr`: объект по хендлу

```cpp
auto h = pmalloc::pptr::ptr<Player>();
if (!h) return;                    // мест нет или нет памяти

h->hp = 100;

pmalloc::pptr::del(h);             // bool
```

Хендл можно копировать: после `del` все копии становятся пустыми.

| Вызов | После `del` |
|---|---|
| `if (h)` | `false` |
| `h.get()` | `nullptr` |
| `h->` | ✅ `abort` (UAF) |
| повторный `del` | предупреждение и `false`, **без `abort`** |

| | Что происходит |
|---|---|
| ⚠️ | Сохранённый `T*` из `get()` или `T&` из поля: после `del` это обычный висячий указатель |
| ⚠️ | Забытый `del`: утечка, деструктор не вызовется |
| ⛔ | `h->` или `get()`, пока другой поток может сделать `del`. Нужен `pin_guard` |
| ⛔ | Один и тот же объект `handle` читается и меняется разными потоками. Передавайте копии |
| ✅ | Типы с `alignas(T)` больше 16 выравниваются корректно до 32768 байт; при большем выравнивании аллокация не удаётся и возвращается пустой хендл |

**Подводные камни**

- Живых объектов не больше 4096. До 8 освобождённых слотов каждый поток держит у себя, поэтому в многопоточной программе предел может наступить раньше.
- Деструктор вызывается сразу в `del`, а память возвращается пачками по 512 на поток. `del(h, 0, 1)` отдаёт её немедленно.
- `del(h, 1)` заодно обнуляет переданный хендл, но не его копии (они и так недействительны).
- Предупреждение о double free отключается: `pmalloc::pptr::warn_double_free.store(false)`.

#### `pin_guard`: доступ к общему объекту

```cpp
if (pmalloc::pptr::pin_guard<Player> g{h}) {
    g->hp -= 10;
}
```

Пока `g` жив, `del` из другого потока ждёт. Новые pin после начала `del` не проходят.

| | Что происходит |
|---|---|
| ⛔ | `del` объекта под своим pin: зависание |
| ⛔ | Поток A держит pin на X и удаляет Y, поток B держит pin на Y и удаляет X: взаимная блокировка |
| ⛔ | Указатель или ссылка, вынесенные за пределы жизни `g` |
| ⛔ | Запись в поля из нескольких потоков без атомиков или мьютекса: pin это не мьютекс |

Держите pin коротко: всё это время `del` крутится в ожидании.

---

### Что не входит в safe API

- `pm_malloc`, `pm_free`, `pm_realloc`, `pm_new`, `pm_delete`: сырые указатели. Двойное и чужое освобождение не ловятся. `pm_new<T>` учитывает `alignof(T)` и освобождает блок, если конструктор бросил исключение.
- `str::string`: быстрая строка, а не защитный тип. `s[i]` без проверки, `c_str()` устаревает после изменения строки.
- `pmalloc::job`: задачи не должны бросать исключения, вложенный `parallel_for` может зависнуть.

---

### Шпаргалка

1. Числа: `type<T>`, не трогать `.val` и `safe()`.
2. Долгая ссылка на элемент: `v.reference(i)`, а не `T&`.
3. Объект только у одного потока: `h->`. Общий: `pin_guard`.
4. Ничего не выносить из-под `pin_guard`.
5. Любой сырой указатель: ваша ответственность.
