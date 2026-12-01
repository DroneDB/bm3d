// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ordered_executor.h"

#include <algorithm>
#include <system_error>

namespace bm3d::detail {

OrderedExecutor::OrderedExecutor(int threads) {
	const size_t workers = size_t(std::max(1, threads) - 1);
	workers_.reserve(workers);
	try {
		while(workers_.size() < workers)
			workers_.emplace_back([this] { workerLoop(); });
	} catch(const std::system_error &) {
		//the system has no more threads to give (a thread count in the thousands): the build goes on
		//with the ones it has, which is slower and not wrong
	} catch(...) {
		//the threads that started are joined before they go: no destructor is called for this
		shutdown();
		throw;
	}
}

OrderedExecutor::~OrderedExecutor() {
	shutdown();
}

void OrderedExecutor::shutdown() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stopping_ = true;
	}
	changed_.notify_all();
	for(std::thread &worker: workers_)
		if(worker.joinable())
			worker.join();
	workers_.clear();

	//the tasks that will not run are let go of with what they captured, and not with the lock held: that
	//may give bytes back to a budget, which takes it
	Tasks dropped[2];
	{
		std::lock_guard<std::mutex> lock(mutex_);
		dropped[0].swap(waiting_);
		dropped[1].swap(ready_);
	}
	for(Tasks &tasks: dropped)
		for(auto &task: tasks) {
			task.second->work = nullptr;
			task.second->waiters = nullptr;
		}
	//a long chain of tasks goes one by one, each being in the list when the one that waits for it lets go of it
	for(Tasks &tasks: dropped)
		for(auto &task: tasks)
			task.second->dependencies.clear();
}

void OrderedExecutor::enqueue(const StatePtr &state, const std::vector<TaskHandle> &after) {
	//whatever asks for memory comes first: when there is none the task is not known to anyone, and the
	//threads, which end tasks and start those that waited for them, ask for none
	state->dependencies.reserve(after.size());
	for(const TaskHandle &dependency: after)
		if(dependency.state_)
			state->dependencies.push_back(dependency.state_);
	state->places.resize(state->dependencies.size());
	state->sequence = nextSequence_.fetch_add(1);
	Tasks entry;
	entry.emplace(state->sequence, state);

	bool runNow = false;
	bool queued = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		for(size_t i = 0; i < state->places.size(); i++) {
			executor_detail::TaskState &dependency = *state->dependencies[i];
			if(dependency.complete.load(std::memory_order_acquire))
				continue;
			executor_detail::TaskState::Waiter &place = state->places[i];
			place.task = state.get();
			place.next = dependency.waiters;
			dependency.waiters = &place;
			state->waitingFor++;
		}
		if(state->waitingFor > 0) {
			waiting_.insert(entry.extract(entry.begin()));
		} else if(workers_.empty()) {
			runNow = true;
		} else {
			ready_.insert(entry.extract(entry.begin()));
			queued = true;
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
	StatePtr state = std::move(ready_.begin()->second);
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

	{
		std::lock_guard<std::mutex> lock(mutex_);
		state->error = error;
		state->complete.store(true, std::memory_order_release);
		executor_detail::TaskState::Waiter *waiter = state->waiters;
		state->waiters = nullptr;
		while(waiter) {
			//the list is in the tasks that wait, which may run as soon as the lock is given back
			executor_detail::TaskState &task = *waiter->task;
			waiter = waiter->next;
			if(--task.waitingFor == 0)
				ready_.insert(waiting_.extract(task.sequence));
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
		const uint64_t used = used_->load();
		return used <= own_ || (bytes <= limit_ && used <= limit_ - bytes);
	});
	peak_ = std::max(peak_, used_->fetch_add(bytes) + bytes);
	//given back by the thread that drops the last copy, which wakes the one that waits for the bytes
	return Hold(used_.get(), [bytes, used = used_, executor = &executor_](void *) {
		used->fetch_sub(bytes);
		executor->wake();
	});
}

} //namespace
