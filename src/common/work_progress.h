// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// How a stage of the build tells how far it has got: an amount of work it has to do and the amount
// it has done, in units of its own (the bytes of a file, the triangles of a level, the nodes of a
// model). The stage does not know what the whole build is, nor what the caller does with the
// numbers; whoever listens (see ProgressReporter) turns them into a fraction of the build.

#ifndef BM3D_WORK_PROGRESS_H
#define BM3D_WORK_PROGRESS_H

#include <algorithm>
#include <cstdint>

namespace bm3d::detail {

class WorkProgress {
public:
	virtual ~WorkProgress() = default;

	//The stage has `units` more work to do than it has told so far. May come again as the stage
	//learns more (the levels of a model are not known until they are made).
	virtual void expect(uint64_t units) = 0;
	//The stage has done `units` more of its work
	virtual void advance(uint64_t units) = 0;
};

//What a stage that reads a long input keeps to tell a WorkProgress its position: it is given the
//position (the offset in a file, the number of the element) as often as the stage likes, and
//passes on the difference only once it makes a thousandth of the work, so that a line of a file
//costs no more than a comparison. Does nothing without a WorkProgress.
class WorkMeter {
public:
	void attach(WorkProgress *sink) { sink_ = sink; }

	//The stage will have read `units` in all. Only the first call counts: a loader asks for
	//each of its reads, and the units are told once.
	void begin(uint64_t units) {
		if(begun_)
			return;
		begun_ = true;
		step_ = std::max<uint64_t>(1, units / 1024);
		if(sink_)
			sink_->expect(units);
	}

	//The stage is at `position` units from its start; positions only grow
	void at(uint64_t position) {
		if(sink_ && position >= reported_ + step_)
			report(position);
	}

	//The stage is done: tells what the steps left
	void end(uint64_t position) {
		if(sink_ && position > reported_)
			report(position);
	}

private:
	void report(uint64_t position) {
		sink_->advance(position - reported_);
		reported_ = position;
	}

	WorkProgress *sink_ = nullptr;
	bool begun_ = false;
	uint64_t step_ = 1;
	uint64_t reported_ = 0;
};

} //namespace

#endif // BM3D_WORK_PROGRESS_H
