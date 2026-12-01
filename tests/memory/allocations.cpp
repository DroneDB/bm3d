// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "allocations.h"

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>

namespace {

std::atomic<uint64_t> allocated{0};
std::atomic<uint64_t> peak{0};

constexpr long kNever = -1;
thread_local long failAfter = kNever;
thread_local bool failEvery = false;

// The size of a block is kept in front of it, in as much as keeps its alignment
constexpr size_t kHeader = alignof(std::max_align_t) > sizeof(size_t) ? alignof(std::max_align_t) : sizeof(size_t);

void* allocate(size_t size) {
    if (failEvery)
        return nullptr;
    if (failAfter != kNever && failAfter-- == 0)
        return nullptr;
    void* block = std::malloc(size + kHeader);
    if (!block)
        return nullptr;
    *static_cast<size_t*>(block) = size;
    const uint64_t now = allocated.fetch_add(size) + size;
    uint64_t most = peak.load();
    while (now > most && !peak.compare_exchange_weak(most, now)) {
    }
    return static_cast<char*>(block) + kHeader;
}

void release(void* memory) noexcept {
    if (!memory)
        return;
    void* block = static_cast<char*>(memory) - kHeader;
    allocated.fetch_sub(*static_cast<size_t*>(block));
    std::free(block);
}

void* allocateOrThrow(size_t size) {
    void* memory = allocate(size);
    if (!memory)
        throw std::bad_alloc();
    return memory;
}

}  // namespace

void* operator new(size_t size) { return allocateOrThrow(size); }
void* operator new[](size_t size) { return allocateOrThrow(size); }
void* operator new(size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void* operator new[](size_t size, const std::nothrow_t&) noexcept { return allocate(size); }
void operator delete(void* memory) noexcept { release(memory); }
void operator delete[](void* memory) noexcept { release(memory); }
void operator delete(void* memory, size_t) noexcept { release(memory); }
void operator delete[](void* memory, size_t) noexcept { release(memory); }
void operator delete(void* memory, const std::nothrow_t&) noexcept { release(memory); }
void operator delete[](void* memory, const std::nothrow_t&) noexcept { release(memory); }

namespace bm3dtest {

uint64_t allocatedBytes() { return allocated.load(); }
uint64_t peakAllocatedBytes() { return peak.load(); }
void resetPeakAllocatedBytes() { peak.store(allocated.load()); }

void failAllocationAfter(long count) { failAfter = count; }
void failAllocations() { failEvery = true; }
void allowAllocations() {
    failAfter = kNever;
    failEvery = false;
}

}  // namespace bm3dtest
