// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The pieces of a texture that is repeated, along one axis. A floor may repeat a picture of a few texels a million
// times: the pieces that are alike are one run of them.

#ifndef BM3D_REPEAT_RUNS_H
#define BM3D_REPEAT_RUNS_H

#include <algorithm>
#include <vector>

namespace bm3d::detail {

//`count` pieces of `length` texels from `source` of the repeat, the first at `start` and each a period after the
//one before
struct RepeatRun {
	int start, source, length, count;
};

//The pieces that the texels [origin, origin + length) of the repeats of `period` texels are in: the whole repeats,
//and the one that is cut at either end.
//
//The tiles that a piece reads are asked of the cache once for a run, and reading the pieces one by one they are
//asked for each time. The cache lets go of the tile that was asked for the longest ago: a sequence of tiles
//that is asked for a second time finds and misses the same tiles as a third time and all that follow, gets the
//same pixels, and leaves the cache as it was. The first time may find others, with their pixels as they
//were and not as they come back from the scratch file. So the first whole piece is a run of its own.
inline std::vector<RepeatRun> repeatRuns(int period, int origin, int length) {
	std::vector<RepeatRun> runs;
	for(int at = 0; at < length;) {
		const int source = (((origin + at) % period) + period) % period;
		const int size = std::min(length - at, period - source);
		runs.push_back({at, source, size, 1});
		at += size;
		const int alike = size == period ? (length - at) / period : 0;
		if(alike > 0)
			runs.push_back({at, 0, period, alike});
		at += alike * period;
	}
	return runs;
}

} //namespace

#endif // BM3D_REPEAT_RUNS_H
