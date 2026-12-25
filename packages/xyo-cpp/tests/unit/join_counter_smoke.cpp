// JoinCounter (shared broadcast-and-wait pending counter) smoke test.
//
// Verifies the exactly-once membership protocol the sender pollers rely on:
// attach increments once, leave decrements once and is idempotent, every
// activation-end path (releaseFinished, destruction) leaves the join, and
// re-attaching to a new counter releases the old join first. Concurrency
// smoke: many receivers attaching/leaving one counter from worker threads
// must settle at exactly zero pending.
#include "../../src/engine/thread.hpp"

#include <cassert>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using namespace xyo;

int main() {
    // Basic attach/leave + idempotence.
    {
        auto counter = std::make_shared<JoinCounter>();
        assert(counter->done());
        Thread t("top");
        t.attachJoin(counter);
        assert(counter->pending.load() == 1);
        assert(!counter->done());
        assert(t.inJoin());
        t.leaveJoin();
        assert(counter->pending.load() == 0);
        assert(counter->done());
        assert(!t.inJoin());
        // Second leave is a no-op (never negative).
        t.leaveJoin();
        assert(counter->pending.load() == 0);
    }
    // Re-attach to a different counter leaves the old one exactly once.
    {
        auto a = std::make_shared<JoinCounter>();
        auto b = std::make_shared<JoinCounter>();
        Thread t("top");
        t.attachJoin(a);
        t.attachJoin(b);
        assert(a->pending.load() == 0);
        assert(b->pending.load() == 1);
        // Re-attaching the same counter is a no-op.
        t.attachJoin(b);
        assert(b->pending.load() == 1);
        t.leaveJoin();
        assert(b->pending.load() == 0);
    }
    // releaseFinished() leaves the join.
    {
        auto counter = std::make_shared<JoinCounter>();
        Thread t("top");
        t.attachJoin(counter);
        t.releaseFinished();
        assert(counter->pending.load() == 0);
        assert(!t.inJoin());
    }
    // Destruction leaves the join (runtime-teardown safety net).
    {
        auto counter = std::make_shared<JoinCounter>();
        {
            Thread t("top");
            t.attachJoin(counter);
            assert(counter->pending.load() == 1);
        }
        assert(counter->pending.load() == 0);
    }
    // Null attach is allowed and counted as no membership.
    {
        Thread t("top");
        t.attachJoin(nullptr);
        assert(!t.inJoin());
        t.leaveJoin();
    }
    // Concurrency smoke: 8 workers x 2000 attach/leave cycles on one
    // counter, each worker owning its Thread. Final pending must be 0
    // and done() must become true only after the last leave.
    {
        auto counter = std::make_shared<JoinCounter>();
        constexpr int kWorkers = 8;
        constexpr int kCycles = 2000;
        std::vector<std::thread> workers;
        workers.reserve(kWorkers);
        for (int w = 0; w < kWorkers; ++w) {
            workers.emplace_back([counter] {
                Thread t("top");
                for (int i = 0; i < kCycles; ++i) {
                    t.attachJoin(counter);
                    (void)counter->done();
                    t.leaveJoin();
                }
            });
        }
        for (auto& th : workers) th.join();
        assert(counter->pending.load() == 0);
        assert(counter->done());
    }
    std::printf("join_counter_smoke: OK\n");
    return 0;
}
