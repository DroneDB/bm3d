// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The one place the builder starts threads. Work is handed over as tasks, which run on the threads
// of the executor in the order they were submitted, once the tasks they wait for are done, and whose
// results are taken by the calling thread in the order it chooses, which is what keeps the file the
// same whatever the number of threads: everything that changes the state of the build is done by the
// calling thread, in the order of the serial build, and the threads only compute values from a state
// that nothing changes meanwhile.

#ifndef BM3D_ORDERED_EXECUTOR_H
#define BM3D_ORDERED_EXECUTOR_H

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace bm3d::detail {

namespace executor_detail {

struct TaskState {
	//A task in the list of the tasks that wait for another: it belongs to the one that waits, which makes
	//room for all of them when it is submitted, so that putting it in a list needs no memory
	struct Waiter {
		TaskState *task = nullptr;
		Waiter *next = nullptr;
	};

	//what the task does, until it has run; the task keeps nothing it captured once it is done
	std::function<void()> work;
	//the tasks that must be done before it runs, until it has run, and its places in their lists
	std::vector<std::shared_ptr<TaskState>> dependencies;
	std::vector<Waiter> places;
	//the tasks that wait for this one (only the executor reads it, with its lock). It does not own them:
	//a task that has not run belongs to the executor, and to whoever has a handle of it
	Waiter *waiters = nullptr;
	size_t waitingFor = 0;
	uint64_t sequence = 0;
	std::exception_ptr error;
	std::atomic<bool> complete{false};
};

template<class T>
struct ResultState: TaskState {
	std::optional<T> value;
};

} //namespace

//What a task gives back. A copy shares the task: the value is kept until the last copy goes.
class TaskHandle {
public:
	TaskHandle() = default;
	bool isValid() const { return bool(state_); }
	//Whether the task is done, with a value or with the exception it threw
	bool isDone() const { return state_ && state_->complete.load(std::memory_order_acquire); }
	//Whether the task is done and threw
	bool failed() const { return isDone() && state_->error != nullptr; }
	//The exception the task threw; null when it did not, or is not done
	std::exception_ptr error() const { return isDone() ? state_->error : nullptr; }
	//Tells copies of one handle from other tasks
	const void *identity() const { return state_.get(); }

protected:
	explicit TaskHandle(std::shared_ptr<executor_detail::TaskState> state): state_(std::move(state)) {}
	std::shared_ptr<executor_detail::TaskState> state_;
	friend class OrderedExecutor;
};

//The result of a task of type T
template<class T>
class TaskResult: public TaskHandle {
public:
	TaskResult() = default;

	//A result that is there already, which needs no executor
	static TaskResult ofValue(T value) {
		auto state = std::make_shared<executor_detail::ResultState<T>>();
		state->value.emplace(std::move(value));
		state->complete.store(true, std::memory_order_release);
		return TaskResult(state);
	}

	//The value of a task that is done, or the exception it threw. Does not wait: a task that is
	//not done is a mistake of whoever asks (see OrderedExecutor::wait), and throws std::logic_error.
	const T &get() const {
		if(!isDone())
			throw std::logic_error("the result of a task that is not done was asked for");
		if(state_->error)
			std::rethrow_exception(state_->error);
		return *static_cast<executor_detail::ResultState<T> *>(state_.get())->value;
	}

private:
	explicit TaskResult(std::shared_ptr<executor_detail::ResultState<T>> state): TaskHandle(std::move(state)) {}
	friend class OrderedExecutor;
};

//Runs tasks on `threads` threads in all: the one that submits and threads - 1 of its own. With one
//thread it starts none and runs each task when it is submitted, in the order of submission, which
//is the serial build.
//
//The tasks are taken in the order they were submitted. A task that waits for others (its
//`after`) does not run until they are done, and does not hold a thread while it waits, so a thread
//is never blocked on work that is behind it in the queue: the tasks wait only for tasks that were
//submitted before them. The thread that submits takes part when it waits for a result (wait,
//helpUntil): it runs the tasks that are ready, the oldest first, instead of idling.
//
//A task that throws is done with that exception, which whoever asks for its result gets; a task
//whose `after` has one that threw is done with the exception of the first of them, without running.
//The tasks are not stopped when one fails: the executor, when it is destroyed, drops the ones that
//have not started, waits for those that run, and joins its threads.
//
//Used from one thread: the one that creates it, submits, and waits. A task must not submit or wait.
class OrderedExecutor {
public:
	explicit OrderedExecutor(int threads);
	//Stops the threads (see shutdown)
	~OrderedExecutor();
	OrderedExecutor(const OrderedExecutor &) = delete;
	OrderedExecutor &operator=(const OrderedExecutor &) = delete;

	//The threads the executor keeps busy, the calling one included: the number asked for, or fewer when the
	//system would not start them all
	int threads() const { return int(workers_.size()) + 1; }
	//The threads it started
	int workerCount() const { return int(workers_.size()); }
	//The tasks submitted so far, which is the sequence number of the next
	uint64_t submitted() const { return nextSequence_.load(); }

	//Submits fn, to run when every task of `after` is done. Handles that are not valid are ignored.
	//Runs it at once, in the order of the call, when there is no thread to run it.
	template<class F>
	TaskResult<std::invoke_result_t<F &>> submit(F fn, const std::vector<TaskHandle> &after = {}) {
		using T = std::invoke_result_t<F &>;
		auto state = std::make_shared<executor_detail::ResultState<T>>();
		executor_detail::ResultState<T> *raw = state.get();
		state->work = [raw, fn = std::move(fn)]() mutable { raw->value.emplace(fn()); };
		enqueue(state, after);
		return TaskResult<T>(std::move(state));
	}

	//Runs the ready tasks on the calling thread, the oldest first, until `done` holds; waits, when
	//there is none ready, for a task on another thread to end. `done` is called with the executor's
	//lock held, from the calling thread only: it only reads (atomics, results).
	void helpUntil(const std::function<bool()> &done);
	//The same until the task is done
	void wait(const TaskHandle &task);
	void waitAll(const std::vector<TaskHandle> &tasks);
	//Runs the oldest ready task on the calling thread, if there is one
	bool runOne();
	//Wakes the thread that waits in helpUntil, for a condition that changed without a task ending
	void wake();

	//Waits for the tasks that run, joins the threads, and drops the tasks that have not started: they are
	//never done, and what they captured goes now, even when a handle of them is kept. Idempotent.
	void shutdown();

private:
	using StatePtr = std::shared_ptr<executor_detail::TaskState>;
	//Tasks by the order they were submitted in. A task is put in one when it is submitted and moved to
	//the other, or taken out, without memory being asked for, which a thread that ends a task could not
	//report that there is none of.
	using Tasks = std::map<uint64_t, StatePtr>;

	void enqueue(const StatePtr &state, const std::vector<TaskHandle> &after);
	void workerLoop();
	//Runs the task and makes it done, with the lock not held; the tasks that waited for it become ready
	void run(const StatePtr &state);
	//with the lock held
	StatePtr takeReady();

	std::mutex mutex_;
	std::condition_variable changed_;
	Tasks waiting_; //the tasks that wait for others
	Tasks ready_;   //the tasks that nothing keeps from running
	std::atomic<uint64_t> nextSequence_{0};
	bool stopping_ = false;
	std::vector<std::thread> workers_;
};

//The bytes of memory that the work in flight may hold, so that the threads do not run ahead of what
//the memory takes: the calling thread reserves the bytes a task needs before it submits it, and
//the task gives them back when it is done. Reserving waits (running the tasks that are ready) until
//the bytes fit, and a reservation is always granted when nothing is held, however large, so that a
//node that needs more than the whole budget is built alone.
//
//Only the calling thread reserves, and the tasks it waits for were all submitted before: they do not
//wait for it, so the wait ends. For that a hold lives in the closure of the task that uses the bytes
//and goes with it when it has run; a result that waits to be taken by the calling thread holds none (the
//calling thread bounds those itself), because the calling thread must never wait for the budget while
//what holds it is waiting for the calling thread. The one exception is what the calling thread holds
//for the tasks it is preparing, which it says with Own: a reservation does not wait for those bytes.
class ByteBudget {
public:
	//What a reservation holds: the bytes are given back when the last copy is gone, which may be after the
	//budget is (a task that is still running when the work it is part of was left), but not after the executor
	using Hold = std::shared_ptr<void>;

	//For as long as it lives, the calling thread keeps `bytes` that it reserved, for a task that it has not
	//submitted yet: what it reserves meanwhile is granted as if nothing were held when only those are, and
	//does not wait for what it would have to give back itself
	class Own {
	public:
		Own(ByteBudget &budget, uint64_t bytes): budget_(budget), bytes_(bytes) { budget_.own_ += bytes_; }
		~Own() { budget_.own_ -= bytes_; }
		Own(const Own &) = delete;
		Own &operator=(const Own &) = delete;

	private:
		ByteBudget &budget_;
		uint64_t bytes_;
	};

	//For as long as it lives, the budget is held to `limit` when that is less than its own
	class Lowered {
	public:
		Lowered(ByteBudget &budget, uint64_t limit): budget_(budget), before_(budget.limit_) {
			budget_.limit_ = std::min(before_, limit);
		}
		~Lowered() { budget_.limit_ = before_; }
		Lowered(const Lowered &) = delete;
		Lowered &operator=(const Lowered &) = delete;

	private:
		ByteBudget &budget_;
		uint64_t before_;
	};

	ByteBudget(OrderedExecutor &executor, uint64_t limit);
	ByteBudget(const ByteBudget &) = delete;
	ByteBudget &operator=(const ByteBudget &) = delete;

	Hold reserve(uint64_t bytes);

	uint64_t limit() const { return limit_; }
	uint64_t inUse() const { return used_->load(); }
	//The most bytes held at one time
	uint64_t peak() const { return peak_; }

private:
	OrderedExecutor &executor_;
	//these three only the calling thread reads and writes
	uint64_t limit_;
	uint64_t own_ = 0;
	uint64_t peak_ = 0;
	std::shared_ptr<std::atomic<uint64_t>> used_ = std::make_shared<std::atomic<uint64_t>>(0);
};

//Results taken by the calling thread in the order they were pushed, whichever task ends first: the
//place where the work of the threads becomes a change of the shared state, in the serial order. A
//result that holds an exception throws it at its turn, and the results after it are dropped.
//
//The bytes that the results take, from when they are pushed until they are committed, are counted for
//whoever holds them to a bound by making room for a result before submitting its task; one is always
//admitted.
template<class T>
class OrderedResults {
public:
	using Commit = std::function<void(const T &value)>;

	OrderedResults(OrderedExecutor &executor, Commit commit): executor_(executor), commit_(std::move(commit)) {}

	//Commits the oldest results, waiting for them, until fits(the bytes that the rest take) holds or none is left
	template<class Fits>
	void makeRoom(Fits fits) {
		while(!pending_.empty() && !fits(held_))
			commitOne();
	}
	void push(TaskResult<T> result, uint64_t bytes = 0) {
		pending_.push_back({std::move(result), bytes});
		held_ += bytes;
	}
	size_t pending() const { return pending_.size(); }
	//The bytes they take
	uint64_t bytes() const { return held_; }

	//Commits the results that are done, from the oldest, and stops at the first that is not
	void commitReady() {
		while(!pending_.empty() && pending_.front().result.isDone())
			commitFront();
	}
	//Waits for the oldest result, running tasks meanwhile, and commits it; false when none is pending
	bool commitOne() {
		if(pending_.empty())
			return false;
		executor_.wait(pending_.front().result);
		commitFront();
		return true;
	}
	//Commits every result
	void commitAll() {
		while(commitOne()) {
		}
	}

private:
	struct Pending {
		TaskResult<T> result;
		uint64_t bytes;
	};

	void commitFront() {
		const Pending front = std::move(pending_.front());
		pending_.pop_front();
		try {
			commit_(front.result.get());
		} catch(...) {
			pending_.clear();
			held_ = 0;
			throw;
		}
		held_ -= front.bytes;
	}

	OrderedExecutor &executor_;
	Commit commit_;
	uint64_t held_ = 0;
	std::deque<Pending> pending_;
};

} //namespace

#endif // BM3D_ORDERED_EXECUTOR_H
