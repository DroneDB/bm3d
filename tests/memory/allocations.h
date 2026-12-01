// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The operator new of this test program, which counts the bytes that are allocated and can be told to
// fail. What the image libraries allocate with malloc is not seen.

#pragma once

#include <cstdint>

namespace bm3dtest {

// The bytes that are allocated now, and the most there were since the last resetPeak
uint64_t allocatedBytes();
uint64_t peakAllocatedBytes();
void resetPeakAllocatedBytes();

// The allocations of the calling thread fail (std::bad_alloc) after `count` of them succeeded, one time
// or every time, until allowAllocations
void failAllocationAfter(long count);
void failAllocations();
void allowAllocations();

}  // namespace bm3dtest
