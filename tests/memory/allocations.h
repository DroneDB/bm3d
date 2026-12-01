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

// The most memory of the process that was resident since the last resetPeakResidentBytes, whoever allocated it: the
// number the system keeps. False when it cannot be told, or means nothing (the sanitizers keep memory of
// their own, in proportion to what the program has, and do not give it back).
bool resetPeakResidentBytes();
uint64_t peakResidentBytes();

// The allocations of the calling thread fail (std::bad_alloc) after `count` of them succeeded, one time
// or every time, until allowAllocations
void failAllocationAfter(long count);
void failAllocations();
void allowAllocations();

}  // namespace bm3dtest
