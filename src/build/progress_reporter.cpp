// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "progress_reporter.h"

#include <algorithm>
#include <cmath>

namespace bm3d::detail {

namespace {

//The share of the build that each phase takes, from the times of photogrammetry models of 0.2 to 15
//million triangles on 8 threads: reading the mesh takes from 1% to 12% of the build (it grows with
//the triangles, as the levels do), the textures from 4% to 43% (a model of a few big textures reads
//them quickly, 70 PNG take a third of the build), the levels the most of the rest, and the saving a
//few percent. The mesh has the same share whether textures come or not, because it is the phase that
//comes before it is known.
constexpr double kMeshShare = 0.05;
constexpr double kTexturesShare = 0.20;
constexpr double kLevelsShare = 0.68;
constexpr double kSavingShare = 0.07;

//A report below 1 whatever the work done: only finish() makes 1
const double kLargestUnfinished = std::nextafter(1.0, 0.0);

} //namespace

const char *phaseName(BuildPhase phase) {
	switch(phase) {
	case BuildPhase::ReadingMesh: return "reading-mesh";
	case BuildPhase::ReadingTextures: return "reading-textures";
	case BuildPhase::BuildingLevels: return "building-levels";
	case BuildPhase::Saving: return "saving";
	}
	return "";
}

PhasePlan PhasePlan::beforeTheMesh() {
	return forModel(true);
}

PhasePlan PhasePlan::forModel(bool hasTextures) {
	//what is after the mesh shares what is left of the build in the proportion of its shares
	const double texturesShare = hasTextures ? kTexturesShare : 0;
	const double scale = (1 - kMeshShare) / (texturesShare + kLevelsShare + kSavingShare);
	PhasePlan plan;
	plan.start[int(BuildPhase::ReadingMesh)] = 0;
	plan.start[int(BuildPhase::ReadingTextures)] = kMeshShare;
	plan.start[int(BuildPhase::BuildingLevels)] = kMeshShare + texturesShare * scale;
	plan.start[int(BuildPhase::Saving)] = plan.start[int(BuildPhase::BuildingLevels)] + kLevelsShare * scale;
	plan.start[4] = 1;
	return plan;
}

ProgressReporter::ProgressReporter(const Callback &callback): callback_(callback), plan_(PhasePlan::beforeTheMesh()) {
}

void ProgressReporter::beginAttempt() {
	if(!callback_)
		return;
	plan_ = PhasePlan::beforeTheMesh();
	enter(BuildPhase::ReadingMesh);
}

void ProgressReporter::meshRead(bool hasTextures) {
	if(callback_)
		plan_ = PhasePlan::forModel(hasTextures);
}

void ProgressReporter::begin(BuildPhase phase) {
	if(callback_)
		enter(phase);
}

void ProgressReporter::finish() {
	if(!callback_)
		return;
	last_ = 1;
	callback_(bm3d::BuildProgress{phaseName(BuildPhase::Saving), 1.0});
}

void ProgressReporter::expect(uint64_t units) {
	expected_ += units;
}

void ProgressReporter::advance(uint64_t units) {
	done_ += units;
	report(false);
}

void ProgressReporter::enter(BuildPhase phase) {
	phase_ = phase;
	expected_ = 0;
	done_ = 0;
	report(true);
}

void ProgressReporter::report(bool force) {
	const double from = plan_.start[int(phase_)];
	const double to = plan_.start[int(phase_) + 1];
	const double share = expected_ == 0 ? 0 : std::min(1.0, double(done_) / double(expected_));
	const double fraction = std::min(kLargestUnfinished, std::max(last_, from + (to - from) * share));
	if(!force && !(fraction > last_))
		return;
	last_ = fraction;
	callback_(bm3d::BuildProgress{phaseName(phase_), fraction});
}

} //namespace
