// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The kd-tree puts the plane that splits a leaf at a ratio of its triangles that goes with its axes:
// setAxesOrthogonal and setAxesDiagonal set it. A tree that is loaded before either is called (the
// tests of the tree, a tool that needs one level) splits as the orthogonal one, the axes its
// constructor sets: the ratio was left unset there, and the split read whatever the memory of the
// tree held before. Most of the time that was a ratio between 0 and 1 and the splits only moved;
// a value that is not one put the plane at an element far outside the triangles of the leaf, and a
// build under the thread sanitizer read unmapped memory there.

#include <cstdint>
#include <memory>
#include <new>
#include <string>

#include <gtest/gtest.h>

#include "build/kdtree.h"
#include "io/mesh/meshstream.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

constexpr int kSide = 64;  // squares along each side of the grid
constexpr uint32_t kTrianglesPerBlock = 512;

// Every byte of the memory a tree is made in, before it is made: as a float, 0x3E3E3E3E is about
// 0.19, a ratio that neither setter gives, and that keeps the split among the triangles of the
// leaf, so that a tree that reads it splits elsewhere instead of crashing
constexpr unsigned char kStaleByte = 0x3E;

void pushGrid(StreamSoup& stream) {
    for (int cell = 0; cell < kSide * kSide; cell++) {
        const float x = float(cell % kSide), y = float(cell / kSide);
        const float corners[2][3][2] = {{{0, 0}, {1, 0}, {0, 1}}, {{1, 1}, {0, 1}, {1, 0}}};
        for (const auto& half : corners) {
            Triangle t = {};
            for (int k = 0; k < 3; k++) {
                t.vertices[k].v[0] = x + half[k][0];
                t.vertices[k].v[1] = y + half[k][1];
            }
            t.tex = -1;
            stream.pushTriangle(t);
        }
    }
}

// Loads the grid into the tree, from a stream of its own
void load(KDTreeSoup& tree, const TempDir& dir, const std::string& name) {
    StreamSoup stream(dir.file(name + "_stream").string());
    stream.setMaxMemory(1 << 26);
    pushGrid(stream);
    tree.setMaxMemory(1 << 26);
    tree.setTrianglesPerBlock(kTrianglesPerBlock);
    tree.load(&stream);
}

// A tree made in memory whose bytes are all kStaleByte, as memory that held something else does.
// The bytes are written through a volatile pointer: the compiler may otherwise drop stores to
// memory that a constructor is about to take over.
class StaleTree {
public:
    explicit StaleTree(const std::string& prefix) {
        volatile unsigned char* bytes = storage_->bytes;
        for (size_t i = 0; i < sizeof(storage_->bytes); i++)
            bytes[i] = kStaleByte;
        tree_ = new (storage_->bytes) KDTreeSoup(prefix);
    }
    ~StaleTree() { tree_->~KDTreeSoup(); }
    StaleTree(const StaleTree&) = delete;
    StaleTree& operator=(const StaleTree&) = delete;
    KDTreeSoup& tree() { return *tree_; }

private:
    struct alignas(KDTreeSoup) Storage {
        unsigned char bytes[sizeof(KDTreeSoup)];
    };
    std::unique_ptr<Storage> storage_ = std::make_unique<Storage>();
    KDTreeSoup* tree_ = nullptr;
};

void expectSameSplits(KDTreeSoup& actual, KDTreeSoup& expected) {
    ASSERT_EQ(actual.cells.size(), expected.cells.size());
    for (size_t i = 0; i < actual.cells.size(); i++) {
        const KDCell& a = actual.cells[i];
        const KDCell& e = expected.cells[i];
        EXPECT_EQ(a.split, e.split) << "cell " << i;
        EXPECT_EQ(a.middle, e.middle) << "cell " << i;
        EXPECT_EQ(a.children[0], e.children[0]) << "cell " << i;
        EXPECT_EQ(a.children[1], e.children[1]) << "cell " << i;
    }
}

bool sameSplits(KDTreeSoup& a, KDTreeSoup& b) {
    if (a.cells.size() != b.cells.size())
        return false;
    for (size_t i = 0; i < a.cells.size(); i++)
        if (a.cells[i].split != b.cells[i].split || a.cells[i].middle != b.cells[i].middle)
            return false;
    return true;
}

// The grid is split at a different place for each ratio: otherwise the tests below would pass
// whatever ratio the tree used
TEST(KdTreeAxes, theDiagonalAndTheOrthogonalRatiosSplitTheGridDifferently) {
    TempDir dir;
    KDTreeSoup orthogonal(dir.file("orthogonal").string());
    orthogonal.setAxesOrthogonal();
    load(orthogonal, dir, "orthogonal");
    KDTreeSoup diagonal(dir.file("diagonal").string());
    diagonal.setAxesDiagonal();
    load(diagonal, dir, "diagonal");
    EXPECT_GT(orthogonal.cells.size(), 1u);
    EXPECT_FALSE(sameSplits(orthogonal, diagonal));
}

TEST(KdTreeAxes, aTreeWhoseAxesAreNotSetHasTheRatioOfTheOrthogonalOne) {
    TempDir dir;
    StaleTree stale(dir.file("stale").string());
    KDTreeSoup orthogonal(dir.file("orthogonal").string());
    orthogonal.setAxesOrthogonal();
    EXPECT_EQ(stale.tree().ratio, orthogonal.ratio);
}

TEST(KdTreeAxes, aTreeWhoseAxesAreNotSetSplitsAsTheOrthogonalOne) {
    TempDir dir;
    StaleTree stale(dir.file("stale").string());
    load(stale.tree(), dir, "stale");
    KDTreeSoup orthogonal(dir.file("orthogonal").string());
    orthogonal.setAxesOrthogonal();
    load(orthogonal, dir, "orthogonal");
    expectSameSplits(stale.tree(), orthogonal);
}

}  // namespace
