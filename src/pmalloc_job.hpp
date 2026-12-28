/*

 pmalloc::job thread tools

 created <01.12.26 20:25> 
 
*/

#pragma once
#ifdef _WIN32
#include "pmalloc_win.hpp"
#else
#include STR_PMALLOC_HEADER "pmalloc_posix.hpp"
#endif
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace pmalloc::ext::job {

using u64 = uint64_t;

struct Task {
    void (*run)(void*) noexcept = nullptr;
    void* ctx = nullptr;
    Task* next = nullptr;
    bool tracked = true;
};

struct Tp {
    std::mutex mtx;
    std::condition_variable cv;
    alignas(64) std::atomic<u64> in_flight{0};
    Task* head = nullptr;
    Task* tail = nullptr;
    bool stopping = false;
    std::vector<std::jthread> workers;

    explicit Tp(size_t num_threads = std::thread::hardware_concurrency()) {
        if (num_threads == 0) num_threads = 1;
        workers.reserve(num_threads);
        for (size_t i = 0; i < num_threads; ++i) {
            workers.emplace_back([this]() { worker_loop(); });
        }
    }

    ~Tp() {
        {
            std::lock_guard lock(mtx);
            stopping = true;
        }
        cv.notify_all();
    }

    Tp(const Tp&) = delete;
    Tp& operator=(const Tp&) = delete;

    u64 get() const noexcept {
        return in_flight.load(std::memory_order_acquire);
    }

    void submit(Task* t) {
        t->tracked = true;
        t->next = nullptr;
        in_flight.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(mtx);
            if (tail) { tail->next = t; tail = t; }
            else { head = tail = t; }
        }
        cv.notify_one();
    }

    void submit(void (*fn)(void*) noexcept, void* ctx) {
        struct OwnedTask {
            Task base;
            void (*user_fn)(void*) noexcept;
            void* user_ctx;
        };
        auto* node = static_cast<OwnedTask*>(pmalloc::pm_malloc(sizeof(OwnedTask)));
        if (!node) return;
        node->user_fn = fn;
        node->user_ctx = ctx;
        node->base.ctx = node;
        node->base.tracked = true;
        node->base.run = [](void* p) noexcept {
            auto* n = static_cast<OwnedTask*>(p);
            n->user_fn(n->user_ctx);
            pmalloc::pm_free(n);
        };
        submit(&node->base);
    }

    template <typename Fn>
void parallel_for(size_t begin, size_t end, Fn&& f, size_t grain = 0) {
    if (begin >= end) return;

    const size_t total = end - begin;
    if (grain == 0) {
        grain = std::max<size_t>(1, total / (workers.size() * 4 + 1));
    }

    std::atomic<size_t> next{begin};
    std::atomic<u64> remaining{1};

    struct WorkerCtx {
        std::atomic<size_t>* next;
        size_t end;
        size_t grain;
        Fn* fn;
        std::atomic<u64>* remaining;
    };
    WorkerCtx ctx{&next, end, grain, &f, &remaining};

    struct OwnedWorker {
        Task base;
        WorkerCtx* ctx;
    };

    const size_t num_tasks = std::min(workers.size(), (total + grain - 1) / grain);
    {
        std::lock_guard lock(mtx);
        for (size_t i = 0; i < num_tasks; ++i) {
            auto* node = static_cast<OwnedWorker*>(pmalloc::pm_malloc(sizeof(OwnedWorker)));
            if (!node) continue;
            node->ctx = &ctx;
            node->base.ctx = node;
            node->base.tracked = false;
            node->base.next = nullptr;
            node->base.run = [](void* p) noexcept {
                auto* n = static_cast<OwnedWorker*>(p);
                auto& c = *n->ctx;
                while (true) {
                    const size_t cb = c.next->fetch_add(c.grain, std::memory_order_relaxed);
                    if (cb >= c.end) break;
                    const size_t ce = std::min(cb + c.grain, c.end);
                    for (size_t j = cb; j < ce; ++j) (*c.fn)(j);
                }
                c.remaining->fetch_sub(1, std::memory_order_release);
                pmalloc::pm_free(n);
            };
            remaining.fetch_add(1, std::memory_order_relaxed);
            if (tail) { tail->next = &node->base; tail = &node->base; }
            else { head = tail = &node->base; }
        }
    }
    cv.notify_all();

    while (true) {
        const size_t cb = next.fetch_add(grain, std::memory_order_relaxed);
        if (cb >= end) break;
        const size_t ce = std::min(cb + grain, end);
        for (size_t j = cb; j < ce; ++j) f(j);
    }

    remaining.fetch_sub(1, std::memory_order_release);

    uint32_t spins = 0;
    while (remaining.load(std::memory_order_acquire) != 0) {
        if (spins < 64) {
            pmalloc::pptr::cpu_relax();
            ++spins;
        } else {
            std::this_thread::yield();
        }
    }
}

    void wait_all() {
        u64 cur = in_flight.load(std::memory_order_acquire);
        while (cur != 0) {
            in_flight.wait(cur, std::memory_order_acquire);
            cur = in_flight.load(std::memory_order_acquire);
        }
    }

private:
    void worker_loop() {
        while (true) {
            Task* t = nullptr;
            {
                std::unique_lock lock(mtx);
                cv.wait(lock, [this]() { return stopping || head != nullptr; });
                if (stopping && head == nullptr) return;
                t = head;
                head = head->next;
                if (!head) tail = nullptr;
            }
            const bool tracked = t->tracked;
            t->run(t->ctx);
            if (tracked) {
                if (in_flight.fetch_sub(1, std::memory_order_release) == 1) {
                    in_flight.notify_all();
                }
            }
        }
    }
};

} // namespace pmalloc::ext::job