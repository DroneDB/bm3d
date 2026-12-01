// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ordered_executor.h"

#include <algorithm>
#include <system_error>

namespace bm3d::detail {

OrderedExecutor::OrderedExecutor(int threads) {
	for(int i = 1; i < std::max(1, threads); i++) {
		try {
			workers_.emplace_back([this] { workerLoop(); });
		} catch(const std::system_error &) {
			//the system has no more threads to give (a thread count in the thousands): the build goes on
			//with the ones it has, which is slower and not wrong
			break;
		}
	}
}

OrderedExecutor::~OrderedExecutor() {
	shutdown();
}

void OrderedExecutor::shutdown() {
	std::map<uint64_t, StatePtr> dropped;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stopping_ = true;
		dropped.swap(ready_);
	}
	//what the dropped tasks captured may give bytes back to a budget, which takes the lock
	dropped.clear();
	changed_.notify_all();
	for(std::thread &worker: workers_)
		if(worker.joinable())
			worker.join();
	workers_.clear();
}

void OrderedExecutor::enqueue(const StatePtr &state, const std::vector<TaskHandle> &after) {
	state->sequence = nextSequence_.fetch_add(1);
	bool runNow = false;
	bool queued = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		for(const TaskHandle &dependency: after) {
			if(!dependency.state_)
				continue;
			state->dependencies.push_back(dependency.state_);
			if(!dependency.state_->complete.load(std::memory_order_acquire)) {
				dependency.state_->dependents.push_back(state);
				state->waitingFor++;
			}
		}
		if(state->waitingFor == 0) {
			if(workers_.empty()) {
				runNow = true;
			} else {
				ready_.emplace(state->sequence, state);
				queued = true;
			}
		}
	}
	if(runNow)
		run(state);
	else if(queued)
		changed_.notify_all();
}

OrderedExecutor::StatePtr OrderedExecutor::takeReady() {
	if(ready_.empty())
		return nullptr;
	StatePtr state = ready_.begin()->second;
	ready_.erase(ready_.begin());
	return state;
}

void OrderedExecutor::run(const StatePtr &state) {
	std::exception_ptr error;
	for(const StatePtr &dependency: state->dependencies) {
		if(dependency->error) {
			error = dependency->error;
			break;
		}
	}
	if(!error) {
		try {
			state->work();
		} catch(...) {
			error = std::current_exception();
		}
	}
	//what the task captured goes now, not when the last copy of its result does
	state->work = nullptr;
	state->dependencies.clear();

	std::vector<StatePtr> dependents;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		state->error = error;
		state->complete.store(true, std::memory_order_release);
		dependents.swap(state->dependents);
		for(const StatePtr &dependent: dependents) {
			if(--dependent->waitingFor == 0 && !stopping_)
				ready_.emplace(dependent->sequence, dependent);
		}
	}
	changed_.notify_all();
}

void OrderedExecutor::workerLoop() {
	std::unique_lock<std::mutex> lock(mutex_);
	for(;;) {
		changed_.wait(lock, [this] { return stopping_ || !ready_.empty(); });
		if(stopping_)
			return;
		const StatePtr state = takeReady();
		lock.unlock();
		run(state);
		lock.lock();
	}
}

void OrderedExecutor::helpUntil(const std::function<bool()> &done) {
	std::unique_lock<std::mutex> lock(mutex_);
	for(;;) {
		if(done())
			return;
		if(const StatePtr state = takeReady()) {
			lock.unlock();
			run(state);
			lock.lock();
			continue;
		}
		changed_.wait(lock);
	}
}

void OrderedExecutor::wait(const TaskHandle &task) {
	if(!task.state_)
		return;
	const executor_detail::TaskState *state = task.state_.get();
	helpUntil([state] { return state->complete.load(std::memory_order_acquire); });
}

void OrderedExecutor::waitAll(const std::vector<TaskHandle> &tasks) {
	for(const TaskHandle &task: tasks)
		wait(task);
}

bool OrderedExecutor::runOne() {
	StatePtr state;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		state = takeReady();
	}
	if(!state)
		return false;
	run(state);
	return true;
}

void OrderedExecutor::wake() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
	}
	changed_.notify_all();
}

ByteBudget::ByteBudget(OrderedExecutor &executor, uint64_t limit): executor_(executor), limit_(limit) {
}

ByteBudget::Hold ByteBudget::reserve(uint64_t bytes) {
	executor_.helpUntil([this, bytes] {
		const uint64_t used = used_.load();
		return used == 0 || used + bytes <= limit_;
	});
	const uint64_t now = used_.fetch_add(bytes) + bytes;
	uint64_t peak = peak_.load();
	while(now > peak && !peak_.compare_exchange_weak(peak, now)) {
	}
	return Hold(this, [bytes](void *where) { static_cast<ByteBudget *>(where)->release(bytes); });
}

void ByteBudget::release(uint64_t bytes) {
	used_.fetch_sub(bytes);
	executor_.wake();
}

} //namespace
