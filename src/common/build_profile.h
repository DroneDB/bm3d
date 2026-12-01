// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the time of a build goes, for whoever looks for what to speed up. It is off unless the
// environment variable BM3D_PROFILE is 1, and then costs a clock read at the start and end of each
// timed section; off, the sections do nothing, and the build writes what it always wrote.

#ifndef BM3D_BUILD_PROFILE_H
#define BM3D_BUILD_PROFILE_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "logger.h"

namespace bm3d::detail {

//The parts of a build that are timed. The first group are stages of the build, which one thread
//runs after the other: their time is wall time. The second are the stages of making a node, which
//run on several threads at once when the build has them: their time is the sum of the time the
//threads spent in them, which is more than the wall time of the levels when they overlap.
enum class ProfilePhase {
	ReadingMesh,
	ReadingTextures,
	KdTree,
	BuildingLevels,
	Saving,
	//the stages of a node
	NodePrepare,    //the triangles of the node copied, loaded, split along their seams
	TexturePlan,    //the charts of the node, how they are cut and packed
	TileReads,      //the tiles of the textures that the node reads, and their pixels put together
	TileDecode,     //a tile read back from the scratch file
	TileSpill,      //a tile written to the scratch file
	TextureCompose, //the node texture drawn, made smaller, its texels that no triangle draws blanked
	NodeGeometry,   //the node written and its triangles simplified
	TextureEncode,  //the node texture as WebP
	NodeCommit,     //the node put in the graph
	Count
};

namespace profile_detail {

struct PhaseInfo {
	const char *name;
	bool wall;
};

inline const PhaseInfo &info(ProfilePhase phase) {
	static const PhaseInfo phases[] = {
		{"reading-mesh", true},   {"reading-textures", true}, {"kd-tree", true},        {"building-levels", true},
		{"saving", true},         {"node-prepare", false},    {"texture-plan", false},  {"tile-reads", false},
		{"tile-decode", false},   {"tile-spill", false},      {"texture-compose", false}, {"node-geometry", false}, {"texture-encode", false},
		{"node-commit", false},
	};
	return phases[int(phase)];
}

} //namespace

class BuildProfile {
public:
	using Clock = std::chrono::steady_clock;

	//A profile when BM3D_PROFILE is 1, null otherwise
	static std::unique_ptr<BuildProfile> fromEnvironment() {
		return environmentIsOne("BM3D_PROFILE") ? std::unique_ptr<BuildProfile>(new BuildProfile) : nullptr;
	}

	//Safe to call from any thread
	void add(ProfilePhase phase, Clock::duration time) {
		const int i = int(phase);
		nanoseconds_[i].fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count(), std::memory_order_relaxed);
		entered_[i].fetch_add(1, std::memory_order_relaxed);
	}

	//One line for each phase that was entered, in the order of the phases, to the logger
	void report(const Logger &logger) const {
		for(int i = 0; i < int(ProfilePhase::Count); i++) {
			if(entered_[i].load() == 0)
				continue;
			const profile_detail::PhaseInfo &phase = profile_detail::info(ProfilePhase(i));
			char seconds[32];
			std::snprintf(seconds, sizeof seconds, "%.3f", double(nanoseconds_[i].load()) / 1e9);
			warn(logger, std::string("profile ") + phase.name + ": " + seconds + (phase.wall ? " s" : " s of thread time"));
		}
	}

	//Forgets what was timed: a build that is tried again starts from nothing
	void reset() {
		for(int i = 0; i < int(ProfilePhase::Count); i++) {
			nanoseconds_[i] = 0;
			entered_[i] = 0;
		}
	}

private:
	BuildProfile() { reset(); }

	static bool environmentIsOne(const char *name) {
#ifdef _WIN32
		//getenv is flagged as unsafe by MSVC, and its thread safety is not needed here
		char *value = nullptr;
		size_t size = 0;
		const bool found = _dupenv_s(&value, &size, name) == 0 && value != nullptr;
		const bool one = found && std::strcmp(value, "1") == 0;
		std::free(value);
		return one;
#else
		const char *value = std::getenv(name);
		return value && std::strcmp(value, "1") == 0;
#endif
	}

	std::atomic<int64_t> nanoseconds_[int(ProfilePhase::Count)];
	std::atomic<int64_t> entered_[int(ProfilePhase::Count)];
};

//Times the rest of the block it is declared in; does nothing, and reads no clock, for a null profile
class ProfileScope {
public:
	ProfileScope(BuildProfile *profile, ProfilePhase phase): profile_(profile), phase_(phase) {
		if(profile_)
			start_ = BuildProfile::Clock::now();
	}
	~ProfileScope() {
		if(profile_)
			profile_->add(phase_, BuildProfile::Clock::now() - start_);
	}
	ProfileScope(const ProfileScope &) = delete;
	ProfileScope &operator=(const ProfileScope &) = delete;

private:
	BuildProfile *profile_;
	ProfilePhase phase_;
	BuildProfile::Clock::time_point start_;
};

} //namespace

#endif // BM3D_BUILD_PROFILE_H
