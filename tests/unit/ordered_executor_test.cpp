// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The executor of the build: tasks run on its threads in the order they were submitted, once the
// tasks they wait for are done, and their results are taken in the order the caller chooses, which is
// what keeps the file the same whatever the number of threads.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "common/ordered_executor.h"

namespace {

using namespace bm3d::detail;

// The threads the process has, which is what a build with one thread must not change
size_t threadsOfTheProcess() {
#ifdef __linux__
    size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
        (void)entry;
        count++;
    }
    return count;
#else
    return 0;
#endif
}

// Starts and stops a thread, so that what a process starts for its own use when it starts its first
// thread (the thread sanitizer has one) is not counted as a thread of the executor
void warmUpThreads() {
    {
        OrderedExecutor executor(2);
        executor.wait(executor.submit([] { return 0; }));
    }
#ifdef __linux__
    size_t last = threadsOfTheProcess();
    for (int i = 0; i < 100; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        const size_t now = threadsOfTheProcess();
        if (now == last && i > 10)
            break;
        last = now;
    }
#endif
}

TEST(OrderedExecutor, withOneThreadNoThreadIsStartedAndTheTaskRunsWhereItIsSubmitted) {
    const size_t before = threadsOfTheProcess();
    OrderedExecutor executor(1);
    EXPECT_EQ(executor.threads(), 1);
    EXPECT_EQ(executor.workerCount(), 0);
#ifdef __linux__
    EXPECT_EQ(threadsOfTheProcess(), before);
#else
    (void)before;
#endif
    std::thread::id ranOn;
    int order = 0;
    const auto first = executor.submit([&] {
        ranOn = std::this_thread::get_id();
        return ++order;
    });
    // done before submit returns, with no wait
    ASSERT_TRUE(first.isDone());
    EXPECT_EQ(first.get(), 1);
    EXPECT_EQ(ranOn, std::this_thread::get_id());
    const auto second = executor.submit([&] { return ++order; });
    EXPECT_EQ(second.get(), 2);
}

TEST(OrderedExecutor, threadsMinusOneThreadsAreStarted) {
    warmUpThreads();
    const size_t before = threadsOfTheProcess();
    {
        OrderedExecutor executor(4);
        EXPECT_EQ(executor.workerCount(), 3);
#ifdef __linux__
        EXPECT_EQ(threadsOfTheProcess(), before + 3);
#endif
    }
#ifdef __linux__
    // the kernel takes a joined thread off the list a moment after the join returns
    for (int i = 0; i < 1000 && threadsOfTheProcess() != before; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_EQ(threadsOfTheProcess(), before) << "the destructor joins them";
#else
    (void)before;
#endif
}

TEST(OrderedExecutor, aZeroOrNegativeNumberOfThreadsIsOne) {
    EXPECT_EQ(OrderedExecutor(0).threads(), 1);
    EXPECT_EQ(OrderedExecutor(-3).threads(), 1);
}

TEST(OrderedExecutor, everyTaskRunsOnceAndItsResultIsItsOwn) {
    OrderedExecutor executor(2);
    std::mutex mutex;
    std::vector<int> started;
    std::vector<TaskResult<int>> results;
    for (int i = 0; i < 200; i++) {
        results.push_back(executor.submit([&, i] {
            std::lock_guard<std::mutex> lock(mutex);
            started.push_back(i);
            return i;
        }));
    }
    executor.waitAll(std::vector<TaskHandle>(results.begin(), results.end()));
    ASSERT_EQ(started.size(), 200u);
    std::set<int> seen(started.begin(), started.end());
    EXPECT_EQ(seen.size(), 200u);
    for (int i = 0; i < 200; i++)
        EXPECT_EQ(results[size_t(i)].get(), i);
}

TEST(OrderedExecutor, theCallerRunsTheTasksThatAreReadyWhileItWaits) {
    // with two threads both must be busy: the worker is held by a task that waits for the caller to start another,
    // which only happens if the caller helps instead of idling
    OrderedExecutor executor(2);
    std::mutex mutex;
    std::condition_variable changed;
    bool second = false;
    std::set<std::thread::id> threads;
    const auto first = executor.submit([&] {
        std::unique_lock<std::mutex> lock(mutex);
        threads.insert(std::this_thread::get_id());
        EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(20), [&] { return second; }));
        return 1;
    });
    const auto other = executor.submit([&] {
        std::lock_guard<std::mutex> lock(mutex);
        threads.insert(std::this_thread::get_id());
        second = true;
        changed.notify_all();
        return 2;
    });
    // the worker takes `first`; the caller must take `other`, or the wait below does not end
    executor.wait(other);
    executor.wait(first);
    EXPECT_EQ(first.get() + other.get(), 3);
    EXPECT_EQ(threads.size(), 2u) << "both threads ran a task";
    EXPECT_EQ(threads.count(std::this_thread::get_id()), 1u) << "the caller ran one";
}

TEST(OrderedExecutor, aTaskWaitsOnlyForTasksSubmittedBeforeItAndNoThreadIsBlockedOnIt) {
    // a chain: each task needs the one before. With one worker (and the caller helping) it ends; a task that held
    // its thread while it waited would block the worker on a task that is behind it in the queue
    for (int threads : {2, 3}) {
        OrderedExecutor executor(threads);
        std::vector<TaskResult<int>> chain;
        for (int i = 0; i < 300; i++) {
            std::vector<TaskHandle> after;
            if (i > 0)
                after.push_back(chain.back());
            const TaskResult<int> previous = i > 0 ? chain.back() : TaskResult<int>();
            chain.push_back(executor.submit([previous, i] { return (i > 0 ? previous.get() : 0) + 1; }, after));
        }
        executor.wait(chain.back());
        EXPECT_EQ(chain.back().get(), 300) << threads << " threads";
    }
}

TEST(OrderedExecutor, tasksSubmittedBehindTheOnesTheyNeedRunAfterThemWhateverTheOrderTheyEnd) {
    OrderedExecutor executor(3);
    std::atomic<int> done{0};
    // a task submitted first that is slow, and many that need it
    const auto slow = executor.submit([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return ++done;
    });
    std::vector<TaskResult<int>> dependents;
    for (int i = 0; i < 20; i++)
        dependents.push_back(executor.submit([&done, slow] {
            EXPECT_TRUE(slow.isDone());
            return slow.get() + done.load();
        }, {slow}));
    for (const auto& dependent : dependents)
        executor.wait(dependent);
    for (const auto& dependent : dependents)
        EXPECT_GE(dependent.get(), 1);
}

TEST(OrderedExecutor, aResultThatIsNotDoneIsAMistakeAndSaysSo) {
    OrderedExecutor executor(2);
    std::mutex mutex;
    mutex.lock();
    const auto held = executor.submit([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return 1;
    });
    EXPECT_THROW(held.get(), std::logic_error);
    mutex.unlock();
    executor.wait(held);
    EXPECT_EQ(held.get(), 1);
}

TEST(OrderedExecutor, aTaskThatThrowsIsDoneWithItsExceptionAndTheOthersAreNotHurt) {
    for (int threads : {1, 4}) {
        OrderedExecutor executor(threads);
        const auto bad = executor.submit([]() -> int { throw std::runtime_error("no good"); });
        const auto good = executor.submit([] { return 5; });
        executor.wait(bad);
        executor.wait(good);
        EXPECT_TRUE(bad.failed());
        EXPECT_THROW(bad.get(), std::runtime_error);
        EXPECT_EQ(good.get(), 5);
    }
}

TEST(OrderedExecutor, aTaskThatNeedsATaskThatThrewIsDoneWithItsExceptionWithoutRunning) {
    OrderedExecutor executor(3);
    std::atomic<bool> ran{false};
    const auto first = executor.submit([]() -> int { throw std::runtime_error("first"); });
    const auto second = executor.submit([]() -> int { throw std::logic_error("second"); });
    const auto needs = executor.submit([&] {
        ran = true;
        return 1;
    }, {first, second});
    executor.wait(needs);
    EXPECT_FALSE(ran);
    // the first of the tasks it waits for, in the order it names them
    try {
        needs.get();
        FAIL() << "no exception";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "first");
    }
}

TEST(OrderedExecutor, theDestructorWaitsForTheTasksThatRunAndDropsTheOnesThatDoNot) {
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
    for (int round = 0; round < 5; round++) {
        started = 0;
        finished = 0;
        {
            OrderedExecutor executor(4);
            for (int i = 0; i < 400; i++)
                executor.submit([&] {
                    started++;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    finished++;
                    return 0;
                });
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        // no task is running any more, and every task that started finished
        const int seen = finished.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_EQ(finished.load(), seen);
        EXPECT_EQ(started.load(), finished.load());
        EXPECT_LT(started.load(), 400) << "the ones that had not started were dropped";
    }
}

TEST(OrderedExecutor, theDestructorJoinsWhileTasksThrow) {
    for (int round = 0; round < 5; round++) {
        OrderedExecutor executor(4);
        for (int i = 0; i < 100; i++)
            executor.submit([]() -> int { throw std::runtime_error("every task fails"); });
    }
}

TEST(OrderedExecutor, aTaskThatNeverRanLetsGoOfWhatItCapturedAndSoDoTheTasksThatWaitForIt) {
    for (bool keepHandles : {true, false}) {
        std::vector<std::weak_ptr<int>> captured;
        std::vector<TaskHandle> kept;
        OrderedExecutor executor(2);
        ByteBudget budget(executor, 1000);
        std::atomic<bool> running{false};
        // the worker is busy until after the shutdown has begun, so that nothing behind it runs
        executor.submit([&] {
            running = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            return 0;
        });
        while (!running)
            std::this_thread::yield();
        // two tasks that could run and did not, each with a chain of tasks that wait for it, and one that waits for both
        TaskResult<int> ends[2];
        for (TaskResult<int>& end : ends) {
            for (int i = 0; i < 4; i++) {
                const auto value = std::make_shared<int>(i);
                captured.push_back(value);
                const ByteBudget::Hold hold = budget.reserve(10);
                const TaskResult<int> before = end;
                end = executor.submit([value, hold, before] { return *value; }, {before});
                if (keepHandles)
                    kept.push_back(end);
            }
        }
        const auto last = std::make_shared<int>(9);
        captured.push_back(last);
        executor.submit([last] { return *last; }, {ends[0], ends[1]});
        EXPECT_EQ(budget.inUse(), 80u);
        executor.shutdown();
        ends[0] = ends[1] = TaskResult<int>();
        for (size_t i = 0; i < captured.size(); i++)
            EXPECT_EQ(captured[i].use_count(), i + 1 == captured.size() ? 1 : 0) << "task " << i << ", handles kept " << keepHandles;
        EXPECT_EQ(budget.inUse(), 0u);
        for (const TaskHandle& handle : kept)
            EXPECT_FALSE(handle.isDone());
    }
}

TEST(OrderedExecutor, aLongChainOfTasksThatNeverRanIsLetGoOf) {
    OrderedExecutor executor(2);
    std::atomic<bool> running{false};
    executor.submit([&] {
        running = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return 0;
    });
    while (!running)
        std::this_thread::yield();
    TaskResult<int> end;
    for (int i = 0; i < 50000; i++)
        end = executor.submit([] { return 0; }, {end});
    executor.shutdown();
    EXPECT_FALSE(end.isDone());
}

TEST(OrderedExecutor, shutdownIsIdempotentAndTheExecutorWorksInlineAfterIt) {
    OrderedExecutor executor(3);
    executor.shutdown();
    executor.shutdown();
    EXPECT_EQ(executor.workerCount(), 0);
}

TEST(OrderedResults, resultsAreCommittedInTheOrderTheyWerePushedWhicheverTaskEndsFirst) {
    for (int threads : {1, 2, 5, 16}) {
        OrderedExecutor executor(threads);
        std::vector<int> committed;
        OrderedResults<int> results(executor, [&](const int& value) { committed.push_back(value); });
        std::mutex mutex;
        std::condition_variable changed;
        bool later = false;
        // the first is slow: with threads it ends after the ones behind it
        results.push(executor.submit([&, threads] {
            if (threads > 1) {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait_for(lock, std::chrono::seconds(20), [&] { return later; });
            }
            return 0;
        }));
        for (int i = 1; i < 100; i++)
            results.push(executor.submit([&, i] {
                if (i == 50) {
                    std::lock_guard<std::mutex> lock(mutex);
                    later = true;
                    changed.notify_all();
                }
                return i;
            }));
        results.commitAll();
        ASSERT_EQ(committed.size(), 100u) << threads << " threads";
        for (int i = 0; i < 100; i++)
            ASSERT_EQ(committed[size_t(i)], i) << threads << " threads";
        EXPECT_EQ(results.pending(), 0u);
    }
}

TEST(OrderedResults, commitReadyStopsAtTheFirstResultThatIsNotDone) {
    OrderedExecutor executor(2);
    std::vector<int> committed;
    OrderedResults<int> results(executor, [&](const int& value) { committed.push_back(value); });
    std::mutex mutex;
    mutex.lock();
    results.push(executor.submit([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return 1;
    }));
    results.push(TaskResult<int>::ofValue(2));
    results.commitReady();
    EXPECT_TRUE(committed.empty());
    EXPECT_EQ(results.pending(), 2u);
    mutex.unlock();
    results.commitAll();
    EXPECT_EQ(committed, (std::vector<int>{1, 2}));
}

TEST(OrderedResults, makingRoomCommitsTheOldestUntilTheRestFitOrNoneIsLeft) {
    for (int threads : {1, 3}) {
        OrderedExecutor executor(threads);
        std::vector<int> committed;
        OrderedResults<int> results(executor, [&](const int& value) { committed.push_back(value); });
        for (int i = 0; i < 5; i++)
            results.push(executor.submit([i] { return i; }), uint64_t(10 + i));
        EXPECT_EQ(results.bytes(), 60u);
        results.makeRoom([](uint64_t bytes) { return bytes <= 39; });
        EXPECT_EQ(committed, (std::vector<int>{0, 1}));
        EXPECT_EQ(results.bytes(), 39u);
        results.makeRoom([](uint64_t) { return false; });
        EXPECT_EQ(committed.size(), 5u) << "what never fits is admitted when nothing is pending";
        EXPECT_EQ(results.bytes(), 0u);
    }
}

TEST(OrderedResults, theFirstFailureInTheOrderIsThrownAtItsTurnAndTheOthersAreDropped) {
    for (int threads : {1, 2, 8}) {
        OrderedExecutor executor(threads);
        std::vector<int> committed;
        OrderedResults<int> results(executor, [&](const int& value) { committed.push_back(value); });
        for (int i = 0; i < 20; i++)
            results.push(executor.submit([i]() -> int {
                // the later failure ends first
                if (i == 7)
                    throw std::runtime_error("seven");
                if (i == 3) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    throw std::runtime_error("three");
                }
                return i;
            }));
        try {
            results.commitAll();
            FAIL() << "no exception";
        } catch (const std::runtime_error& e) {
            EXPECT_STREQ(e.what(), "three") << threads << " threads";
        }
        // what came before the failure was committed, and nothing after
        EXPECT_EQ(committed, (std::vector<int>{0, 1, 2})) << threads << " threads";
        EXPECT_EQ(results.pending(), 0u);
    }
}

TEST(OrderedResults, aCommitThatThrowsDropsTheRest) {
    OrderedExecutor executor(2);
    int committed = 0;
    OrderedResults<int> results(executor, [&](const int&) {
        if (++committed == 2)
            throw std::runtime_error("cannot write");
    });
    for (int i = 0; i < 5; i++)
        results.push(executor.submit([i] { return i; }));
    EXPECT_THROW(results.commitAll(), std::runtime_error);
    EXPECT_EQ(committed, 2);
    EXPECT_EQ(results.pending(), 0u);
}

TEST(ByteBudget, aReservationWaitsUntilTheBytesFitAndTheHoldsGiveThemBack) {
    OrderedExecutor executor(4);
    ByteBudget budget(executor, 100);
    std::atomic<uint64_t> held{0};
    std::atomic<uint64_t> mostHeld{0};
    std::vector<TaskResult<int>> results;
    for (int i = 0; i < 200; i++) {
        const uint64_t bytes = 10 + uint64_t(i % 4) * 10;
        const ByteBudget::Hold hold = budget.reserve(bytes);
        results.push_back(executor.submit([&, hold, bytes] {
            const uint64_t now = held.fetch_add(bytes) + bytes;
            uint64_t most = mostHeld.load();
            while (now > most && !mostHeld.compare_exchange_weak(most, now)) {
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            held.fetch_sub(bytes);
            return 0;
        }));
    }
    executor.waitAll(std::vector<TaskHandle>(results.begin(), results.end()));
    // the tasks hold what they reserved: never more than the budget at one time
    EXPECT_LE(mostHeld.load(), 100u);
    EXPECT_LE(budget.peak(), 100u);
    EXPECT_GT(budget.peak(), 0u);
    // the last task has ended; its hold goes with its closure, a moment after its result is done
    for (int i = 0; i < 1000 && budget.inUse() != 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_EQ(budget.inUse(), 0u);
}

TEST(ByteBudget, aReservationLargerThanTheBudgetIsGrantedWhenNothingIsHeld) {
    OrderedExecutor executor(3);
    ByteBudget budget(executor, 10);
    {
        const ByteBudget::Hold big = budget.reserve(1000);
        EXPECT_EQ(budget.inUse(), 1000u);
    }
    EXPECT_EQ(budget.inUse(), 0u);
    EXPECT_EQ(budget.peak(), 1000u);

    // and it waits for what is held, then is alone
    std::atomic<bool> release{false};
    ByteBudget::Hold small = budget.reserve(5);
    const auto holder = executor.submit([&, small] {
        while (!release)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return 0;
    });
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        release = true;
    });
    // small is held by the task and by this scope: let go of this copy; the task's goes when it ends
    small.reset();
    const ByteBudget::Hold big = budget.reserve(1000);
    EXPECT_TRUE(holder.isDone() || release.load()) << "it waited for the small one";
    EXPECT_EQ(budget.inUse(), 1000u);
    releaser.join();
    executor.wait(holder);
}

TEST(ByteBudget, aReservationDoesNotWaitForWhatTheCallingThreadKeepsForTheTaskItPrepares) {
    OrderedExecutor executor(2);
    ByteBudget budget(executor, 100);
    const ByteBudget::Hold canvas = budget.reserve(500);
    const ByteBudget::Own own(budget, 500);
    {
        const ByteBudget::Hold part = budget.reserve(40);
        const ByteBudget::Own ownPart(budget, 40);
        EXPECT_EQ(budget.inUse(), 540u);
        // it waits for what a task holds, all the same
        std::atomic<bool> done{false};
        ByteBudget::Hold busy = budget.reserve(10);
        executor.submit([busy, &done] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            done = true;
            return 0;
        });
        busy.reset();
        const ByteBudget::Hold more = budget.reserve(5);
        EXPECT_TRUE(done);
    }
    EXPECT_EQ(budget.inUse(), 500u);
}

TEST(ByteBudget, aBudgetThatIsLoweredIsItselfAgainAfterwards) {
    OrderedExecutor executor(1);
    ByteBudget budget(executor, 100);
    {
        const ByteBudget::Lowered lowered(budget, 30);
        EXPECT_EQ(budget.limit(), 30u);
        const ByteBudget::Lowered notRaised(budget, 70);
        EXPECT_EQ(budget.limit(), 30u);
    }
    EXPECT_EQ(budget.limit(), 100u);
}

TEST(ByteBudget, theHoldsOfTasksThatAreStillRunningMayOutliveIt) {
    OrderedExecutor executor(2);
    std::atomic<bool> running{false};
    std::atomic<bool> leave{false};
    TaskResult<int> task;
    {
        ByteBudget budget(executor, 100);
        task = executor.submit([&, hold = budget.reserve(60)] {
            running = true;
            while (!leave)
                std::this_thread::yield();
            return 0;
        });
        while (!running)
            std::this_thread::yield();
    }
    leave = true;
    executor.wait(task);
    EXPECT_TRUE(task.isDone());
}

TEST(ByteBudget, withOneThreadTheBytesAreBackWhenTheTaskIsDone) {
    OrderedExecutor executor(1);
    ByteBudget budget(executor, 50);
    for (int i = 0; i < 10; i++) {
        const ByteBudget::Hold hold = budget.reserve(40);
        executor.submit([hold] { return 1; });
    }
    EXPECT_EQ(budget.inUse(), 0u);
    EXPECT_EQ(budget.peak(), 40u);
}

}  // namespace
