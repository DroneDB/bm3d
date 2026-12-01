// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Memory that runs out in the executor itself, outside of what a task does, is an exception of the call that
// asked for it and never ends the process: a thread that ends a task asks for none.

#include <atomic>
#include <memory>
#include <new>
#include <thread>

#include <gtest/gtest.h>

#include "allocations.h"
#include "common/ordered_executor.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

TEST(ExecutorOutOfMemory, aThreadThatEndsATaskAsksForNoMemoryToStartTheOnesThatWaitedForIt) {
    OrderedExecutor executor(2);
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<bool> go{false};
    std::atomic<bool> done{false};
    std::atomic<int> ran{0};
    // the worker has no memory from the end of this task to the start of the last of those that wait for it
    const auto first = executor.submit([&] {
        EXPECT_NE(std::this_thread::get_id(), caller);
        while (!go)
            std::this_thread::yield();
        failAllocations();
        return 0;
    });
    TaskResult<int> last;
    for (int i = 0; i < 10; i++)
        last = executor.submit([&, i] {
            ran++;
            if (i == 9) {
                allowAllocations();
                done = true;
            }
            return i;
        }, {first});
    go = true;
    // the caller does not help: the tasks are the worker's
    while (!done)
        std::this_thread::yield();
    executor.wait(last);
    EXPECT_EQ(last.get(), 9);
    EXPECT_EQ(ran, 10);
}

TEST(ExecutorOutOfMemory, anExecutorThatCannotBeMadeJoinsTheThreadsItStarted) {
    bool made = false;
    for (long after = 0; !made; after++) {
        failAllocationAfter(after);
        try {
            OrderedExecutor executor(4);
            allowAllocations();
            made = true;
            EXPECT_EQ(executor.workerCount(), 3);
        } catch (const std::bad_alloc&) {
            allowAllocations();
        }
    }
}

TEST(ExecutorOutOfMemory, aTaskThatCouldNotBeSubmittedNeverRunsAndTheOthersAreNotHurt) {
    bool submitted = false;
    for (long after = 0; !submitted; after++) {
        const auto captured = std::make_shared<int>(1);
        bool ran = false;
        OrderedExecutor executor(2);
        std::atomic<bool> go{false};
        const auto wait = [&go] {
            while (!go)
                std::this_thread::yield();
            return 0;
        };
        const TaskResult<int> first = executor.submit(wait);
        const TaskResult<int> second = executor.submit([] { return 0; }, {first});
        const std::vector<TaskHandle> dependencies = {first, second};
        TaskResult<int> task;
        failAllocationAfter(after);
        try {
            task = executor.submit([&ran, captured] {
                ran = true;
                return *captured;
            }, dependencies);
            allowAllocations();
            submitted = true;
        } catch (const std::bad_alloc&) {
            allowAllocations();
            EXPECT_EQ(captured.use_count(), 1) << "what it captured went with it, after " << after;
        }
        const TaskResult<int> behind = executor.submit([] { return 7; }, {first});
        go = true;
        executor.wait(behind);
        EXPECT_EQ(behind.get(), 7);
        executor.wait(task);
        EXPECT_EQ(ran, submitted);
    }
}

TEST(ExecutorOutOfMemory, aReservationThatFailsHoldsNothing) {
    OrderedExecutor executor(1);
    bool reserved = false;
    for (long after = 0; !reserved; after++) {
        ByteBudget budget(executor, 100);
        failAllocationAfter(after);
        try {
            const ByteBudget::Hold hold = budget.reserve(50);
            allowAllocations();
            reserved = true;
        } catch (const std::bad_alloc&) {
            allowAllocations();
        }
        EXPECT_EQ(budget.inUse(), 0u);
    }
}

}  // namespace
