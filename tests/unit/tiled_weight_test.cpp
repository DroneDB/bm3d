// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The kd-tree cuts a leaf into nodes when the texels its triangles cover weigh more than a node
// holds, down to 32 triangles: the texels of a node all go in one texture, which must stay small
// enough to load, however few the triangles. A tiled texture draws the same texels again and again
// and a node texture holds them once, so its weight alone does not cut a leaf below a sixteenth of
// a node.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

#include <gtest/gtest.h>

#include "build/kdtree.h"
#include "io/mesh/meshstream.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

constexpr uint32_t kTrianglesPerBlock = 4096;
constexpr uint32_t kFloor = kTrianglesPerBlock / 16;
constexpr uint32_t kMinHeavy = 32;  // KDTreeSoup::min_heavy_triangles
constexpr int kSide = 64;  // squares along each side of the grid

// A triangle of the flat grid, whose texture coordinates cover `area` of the texture (of one texel,
// so that the weight of the triangle is its area)
Triangle gridTriangle(int cell, int half, int texture, double area) {
    Triangle t = {};
    const float x = float(cell % kSide), y = float(cell / kSide);
    const float corners[2][3][2] = {{{0, 0}, {1, 0}, {0, 1}}, {{1, 1}, {0, 1}, {1, 0}}};
    const float leg = float(std::sqrt(2 * area));
    const float uvs[3][2] = {{0, 0}, {leg, 0}, {0, leg}};
    for (int k = 0; k < 3; k++) {
        t.vertices[k].v[0] = x + corners[half][k][0];
        t.vertices[k].v[1] = y + corners[half][k][1];
        t.vertices[k].t[0] = uvs[k][0];
        t.vertices[k].t[1] = uvs[k][1];
    }
    t.tex = texture;
    return t;
}

LoadTexture oneTexel(bool tiled) {
    LoadTexture texture("texture.png");
    texture.width = texture.height = 1;
    texture.tiled = tiled;
    return texture;
}

struct Tree {
    TempDir dir;
    StreamSoup stream{dir.file("stream").string()};
    KDTreeSoup tree{dir.file("tree").string()};

    // `area(cell, half)` is the texture area of a triangle and `texture(cell, half)` its texture;
    // textures[i] says whether texture i is tiled. The weight of one unit of area is 1, a leaf is
    // heavy past kTrianglesPerBlock.
    Tree(const std::vector<bool>& tiled, const std::function<int(int, int)>& texture,
         const std::function<double(int, int)>& area) {
        stream.setMaxMemory(1 << 28);
        for (int cell = 0; cell < kSide * kSide; cell++)
            for (int half = 0; half < 2; half++) {
                Triangle t = gridTriangle(cell, half, texture(cell, half), area(cell, half));
                stream.pushTriangle(t);
            }
        for (bool isTiled : tiled)
            tree.textures.push_back(oneTexel(isTiled));
        tree.setMaxMemory(1 << 28);
        tree.setTrianglesPerBlock(kTrianglesPerBlock);
        tree.setMaxWeight(kTrianglesPerBlock);
        tree.texelWeight = 1;
        tree.load(&stream);
    }

    // The triangles that end up in the leaves under a cell
    uint64_t trianglesUnder(int cell) {
        KDCell& c = tree.cells[size_t(cell)];
        if (c.isLeaf())
            return c.block < 0 ? 0 : tree.blockUsed(uint64_t(c.block));
        return trianglesUnder(c.children[0]) + trianglesUnder(c.children[1]);
    }

    // The fewest triangles a leaf had when it was cut: a leaf takes triangles after that, so a
    // cell that was cut has at least as many under it, and the least of them is the floor it was cut at
    uint64_t fewestCut() {
        uint64_t fewest = UINT64_MAX;
        for (size_t i = 0; i < tree.cells.size(); i++)
            if (!tree.cells[i].isLeaf())
                fewest = std::min(fewest, trianglesUnder(int(i)));
        return fewest;
    }
};

const std::function<int(int, int)> kFirstTexture = [](int, int) { return 0; };
// every triangle weighs more than the node holds in 40
const std::function<double(int, int)> kHeavy = [](int, int) { return 1000.0; };

TEST(TiledWeight, theFloorsAreTheOnesTheTestsAssume) {
    EXPECT_EQ(uint32_t(KDTreeSoup::min_heavy_triangles), kMinHeavy);
}

TEST(TiledWeight, theWeightOfATiledTextureAloneDoesNotCutALeafBelowASixteenthOfANode) {
    Tree tiled({true}, kFirstTexture, kHeavy);
    EXPECT_GT(tiled.tree.cells.size(), 1u);
    EXPECT_GE(tiled.fewestCut(), kFloor);
}

TEST(TiledWeight, theWeightOfATextureDrawnOnceStillCutsALeafToThirtyTwoTriangles) {
    Tree untiled({false}, kFirstTexture, kHeavy);
    EXPECT_GE(untiled.fewestCut(), kMinHeavy);
    EXPECT_LT(untiled.fewestCut(), kFloor);
}

// A leaf of two textures, one tiled: the texture drawn once weighs little, so the weight of the
// tiled one cuts the leaf only to the floor of a leaf
TEST(TiledWeight, aMixedLeafWhoseUntiledWeightIsSmallIsNotCutBelowTheFloor) {
    Tree mixed({false, true}, [](int cell, int half) { return (cell + half) % 2; },
               [](int cell, int half) { return (cell + half) % 2 ? 1000.0 : 1.0; });
    EXPECT_GE(mixed.fewestCut(), kFloor);
}

// The weight of the texture drawn once alone passes what a node holds: the leaf is cut small, as
// it always was, whatever the other texture weighs
TEST(TiledWeight, aMixedLeafWhoseUntiledWeightIsLargeIsCutToThirtyTwoTriangles) {
    Tree mixed({false, true}, [](int cell, int half) { return (cell + half) % 2; },
               [](int cell, int half) { return (cell + half) % 2 ? 1.0 : 1000.0; });
    EXPECT_GE(mixed.fewestCut(), kMinHeavy);
    EXPECT_LT(mixed.fewestCut(), kFloor);
}

TEST(TiledWeight, theWeightsOfALeafAreKeptApartThroughTheCuts) {
    Tree mixed({false, true}, [](int cell, int half) { return (cell + half) % 2; },
               [](int cell, int half) { return (cell + half) % 2 ? 7.0 : 3.0; });
    double untiled = 0, tiled = 0;
    uint64_t leaves = 0;
    for (KDCell& cell : mixed.tree.cells)
        if (cell.isLeaf() && cell.block >= 0) {
            untiled += cell.untiledWeight;
            tiled += cell.tiledWeight;
            leaves++;
            // the triangles of a leaf alternate between the textures: about half of each
            const double triangles = double(mixed.tree.blockUsed(uint64_t(cell.block)));
            EXPECT_GT(cell.untiledWeight, 0) << "a leaf of " << triangles << " triangles";
            EXPECT_GT(cell.tiledWeight, 0) << "a leaf of " << triangles << " triangles";
        }
    EXPECT_GT(leaves, 1u);
    EXPECT_NEAR(untiled, 3.0 * kSide * kSide, 0.1);  // the coordinates are floats
    EXPECT_NEAR(tiled, 7.0 * kSide * kSide, 0.1);
}

TEST(TiledWeight, aTextureThatIsNotInTheTreeWeighsNothingAndIsNotTiled) {
    Tree none({true}, [](int, int) { return 5; }, kHeavy);
    for (KDCell& cell : none.tree.cells) {
        EXPECT_EQ(cell.untiledWeight, 0.0);
        EXPECT_EQ(cell.tiledWeight, 0.0);
    }
}

// The leaves are cut by the same rules, so the density counted from them decides the levels that
// only halve the texture: the repeats of a tiled texture are no texels of its leaf past what a node texture holds
TEST(TiledWeight, theTexelsOfTiledTexturesInTheMedianDensityAreLimitedToWhatANodeHolds) {
    Tree tiled({true}, kFirstTexture, kHeavy);
    const double uncapped = tiled.tree.medianTexelsPerTriangle();
    EXPECT_DOUBLE_EQ(uncapped, 1000.0);

    const double cap = 5000;
    tiled.tree.maxTiledTexels = cap;
    const double capped = tiled.tree.medianTexelsPerTriangle();
    EXPECT_LT(capped, uncapped / 4);
    EXPECT_GT(capped, 0.0) << "the texels of a tiled texture are not left out";
    // the leaf of the median holds this many triangles and cap texels, at most
    EXPECT_LE(capped, cap / double(kFloor / 2));
}

TEST(TiledWeight, theTexelsOfATextureDrawnOnceAreNotLimited) {
    Tree untiled({false}, kFirstTexture, kHeavy);
    untiled.tree.maxTiledTexels = 5000;
    EXPECT_DOUBLE_EQ(untiled.tree.medianTexelsPerTriangle(), 1000.0);
}

}  // namespace
