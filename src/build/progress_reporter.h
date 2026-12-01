// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Turns the work the stages of a build report (see WorkProgress) into the fraction of the whole
// build that BuildOptions::progress gets.

#ifndef BM3D_PROGRESS_REPORTER_H
#define BM3D_PROGRESS_REPORTER_H

#include <cstdint>
#include <functional>

#include "bm3d/bm3d.h"
#include "../common/work_progress.h"

namespace bm3d::detail {

//The phases of a build, in the order they come
enum class BuildPhase { ReadingMesh, ReadingTextures, BuildingLevels, Saving };

//The name of a phase in BuildProgress::phase
const char *phaseName(BuildPhase phase);

//Where the phases lie in the fraction of a build: the share of each, which is a guess of how long
//it takes (the reading of the textures, the levels and the saving are the long ones; of a model
//without textures the levels and the saving have what the textures would have had). The one place
//the shares are set.
struct PhasePlan {
	//the fraction at which each phase starts, and the end of the last one
	double start[5];
	//the plan of a build whose phases after the mesh are not known yet: only the mesh has a place
	static PhasePlan beforeTheMesh();
	static PhasePlan forModel(bool hasTextures);
};

//Tells a callback how far a build has got, from the work its stages report, one phase after the
//other. It listens to the stage that runs (the one phase begin() last named) and keeps the
//fraction of the whole build, which only grows: a phase that finds it has more work than it
//thought, or a build that is tried again from the start, does not take it back. No report is 1
//before finish(): the last fraction of the saving is below it, so that a build that fails after
//its work is done does not seem to have succeeded. Without a callback it keeps nothing and costs
//nothing.
class ProgressReporter: private WorkProgress {
public:
	using Callback = std::function<void(const bm3d::BuildProgress &)>;

	explicit ProgressReporter(const Callback &callback);

	//Who the stages tell their work to; null when there is no callback, so they do not count it
	WorkProgress *work() { return callback_ ? this : nullptr; }

	//A try of the build starts: from the first phase, at the fraction the build had reached
	void beginAttempt();
	//The mesh is read: the phases after it are placed knowing if the model has textures
	void meshRead(bool hasTextures);
	//The next phase starts
	void begin(BuildPhase phase);
	//The build succeeded: reports the fraction 1 of the last phase
	void finish();

private:
	void expect(uint64_t units) override;
	void advance(uint64_t units) override;
	void enter(BuildPhase phase);
	//Reports the fraction of the whole build that the work of this phase makes; when `force`, also
	//if it has not grown (the phase is new)
	void report(bool force);

	Callback callback_;
	PhasePlan plan_;
	BuildPhase phase_ = BuildPhase::ReadingMesh;
	uint64_t expected_ = 0;
	uint64_t done_ = 0;
	double last_ = 0;
};

} //namespace

#endif // BM3D_PROGRESS_REPORTER_H
