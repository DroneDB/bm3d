// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The threads of one build and the memory they may hold, shared by the stages that use them.

#ifndef BM3D_BUILD_WORKERS_H
#define BM3D_BUILD_WORKERS_H

#include <cstdint>

#include "../common/ordered_executor.h"

namespace bm3d::detail {

//The executor of a build and the budget of the bytes its tasks hold at the same time, so much for each
//thread: the canvases of the nodes it makes, the tiles those read, and the tiles it spills or reads
//back. The budget is the one place that limit is set; the textures of the model that are decoded
//at the same time have one of their own, which it is part of (see TexAtlas::addTextures).
struct BuildWorkers {
	static constexpr uint64_t kBytesPerThread = uint64_t(64) << 20;

	//threads: the threads the build keeps busy, the calling one included (see OrderedExecutor)
	explicit BuildWorkers(int threads, uint64_t bytesPerThread = kBytesPerThread):
		executor(threads), budget(executor, bytesPerThread * uint64_t(executor.threads())) {}

	OrderedExecutor executor;
	ByteBudget budget;
};

} //namespace

#endif // BM3D_BUILD_WORKERS_H
