// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A node of small charts all over a texture reads many tiles of it. They are not all kept while its
// texture is drawn: with a cache that holds few of them, what the drawing takes stays within the cache and
// the budget of the threads, and the texture is the same as with a cache that holds them all.

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "allocations.h"
#include "build/build_workers.h"
#include "build/node_texture_baker.h"
#include "build/tmesh.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

constexpr int kTiles = 6;  // a side of the texture, in tiles of 1024
constexpr int kSide = kTiles * 1024;
constexpr uint64_t kTileBytes = uint64_t(4) << 20;

// Small triangles with a chart of their own, `perTile` in each tile of the texture, in an order that jumps about
std::vector<Triangle> scatteredTriangles(int perTile) {
    std::vector<Triangle> triangles;
    const int count = kTiles * kTiles * perTile;
    for (int i = 0; i < count; i++) {
        const int place = (i * 17) % count;
        const int tile = place % (kTiles * kTiles);
        const float u = (float(tile % kTiles) + 0.2f + 0.1f * float(place / (kTiles * kTiles) % 5)) / kTiles;
        const float v = (float(tile / kTiles) + 0.3f) / kTiles;
        Triangle triangle = {};
        const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
        for (int k = 0; k < 3; k++) {
            triangle.vertices[k].v[0] = float(i) * 2 + corners[k][0];
            triangle.vertices[k].v[1] = corners[k][1];
            triangle.vertices[k].t[0] = u + corners[k][0] * 8 / kSide;
            triangle.vertices[k].t[1] = v + corners[k][1] * 8 / kSide;
        }
        triangle.tex = 0;
        triangles.push_back(triangle);
    }
    return triangles;
}

struct Baked {
    std::vector<uint32_t> pixels;
    uint64_t measured = 0;    // the most the program allocated while the node was drawn
    uint64_t budgetPeak = 0;
    uint64_t budgetLimit = 0;
};

// The texture of the node `mesh` of a texture that does not fit in a cache of `cache` bytes
Baked bake(const TempDir& dir, const std::vector<Triangle>& triangles, uint64_t cache, int threads, uint64_t threadMemory) {
    BuildWorkers workers(threads, threadMemory);
    NodeTextureBaker::Settings settings;
    settings.maxNodeTextureSide = 1024;
    settings.maxMemory = cache;
    settings.scratchPrefix = pathToUtf8(dir.file("tiles"));
    settings.executor = &workers.executor;
    settings.budget = &workers.budget;
    NodeTextureBaker baker(settings, Logger());
    std::vector<LoadTexture> textures = {LoadTexture(pathToUtf8(dir.file("t.jpg")))};
    EXPECT_TRUE(baker.addTextures(textures));
    baker.beginLevel(0, 1.0f);

    std::vector<Triangle> soupOf = triangles;
    uint32_t size = uint32_t(soupOf.size());
    Soup soup(soupOf.data(), &size, size);
    TMesh mesh, split;
    mesh.load(soup, ColorSource::Vertices);
    split.copyFrom(mesh);
    VertexLayout layout;
    layout.texCoords = true;
    split.splitSeams(layout);

    Baked baked;
    const uint64_t before = allocatedBytes();
    resetPeakAllocatedBytes();
    const NodeTexture texture = baker.bake(split, 0, false);
    baked.measured = peakAllocatedBytes() - before;
    baked.budgetPeak = workers.budget.peak();
    baked.budgetLimit = workers.budget.limit();
    baker.endLevel();
    for (int y = 0; y < texture.image.height(); y++)
        baked.pixels.insert(baked.pixels.end(), texture.image.scanLine(y), texture.image.scanLine(y) + texture.image.width());
    return baked;
}

TEST(NodeDrawingMemory, theTilesOfANodeThatReadsManyAreHeldInParts) {
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int band, int x, int y) {
                  return double((x / 8 * 7 + y / 8 * 13 + band * 50) % 256);
              }));
    const std::vector<Triangle> triangles = scatteredTriangles(3);
    // a cache of two tiles, and two tiles for each thread: the node reads thirty six of them
    const uint64_t cache = 2 * kTileBytes;
    const uint64_t threadMemory = 2 * kTileBytes;
    const Baked serial = bake(dir, triangles, cache, 1, threadMemory);
    for (int threads : {1, 2, 4}) {
        const Baked baked = bake(dir, triangles, cache, threads, threadMemory);
        EXPECT_EQ(baked.pixels, serial.pixels) << threads << " threads";
        EXPECT_GT(baked.budgetPeak, 0u);
        // a tile that is spilled may be reserved for on top of it while a part is prepared, and a budget
        // that is less than the canvas is passed by it
        const uint64_t slack = 4 * kTileBytes;
        EXPECT_LE(baked.budgetPeak, baked.budgetLimit + slack) << threads << " threads";
        EXPECT_LE(baked.measured, baked.budgetLimit + cache + slack + 2 * kTileBytes) << threads << " threads";
        EXPECT_LT(baked.measured, kTiles * kTiles * kTileBytes / 2) << threads << " threads: never half of the tiles at once";
    }
}

TEST(NodeDrawingMemory, packingANodeTakesWhatIsPackedAndNotTheContainer) {
    // a chart that is long and thin: the container that it fits in, a square of 4384 texels, is marked with
    // 77 MB of cells when all of them are filled, and the chart covers a few thousand
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int, int x, int) { return double(x % 200); }));
    Triangle triangle = {};
    const float corners[3][2] = {{0, 0}, {2500, 0}, {0, 4}};
    for (int k = 0; k < 3; k++) {
        triangle.vertices[k].v[0] = corners[k][0];
        triangle.vertices[k].v[1] = corners[k][1];
        triangle.vertices[k].t[0] = 0.1f + corners[k][0] / kSide;
        triangle.vertices[k].t[1] = 0.1f + corners[k][1] / kSide;
    }
    const Baked baked = bake(dir, {triangle}, 2 * kTileBytes, 1, 2 * kTileBytes);
    EXPECT_FALSE(baked.pixels.empty());
    EXPECT_LT(baked.measured, 8 * kTileBytes);
}

TEST(NodeDrawingMemory, aTextureThatANodeRepeatsIsReadInPartsToo) {
    // a floor that repeats the whole texture: it is read once, every tile of it, and made smaller
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int band, int x, int y) {
                  return double((x / 8 * 7 + y / 8 * 13 + band * 50) % 256);
              }));
    std::vector<Triangle> triangles;
    Triangle triangle = {};
    const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    for (int k = 0; k < 3; k++) {
        triangle.vertices[k].v[0] = corners[k][0];
        triangle.vertices[k].v[1] = corners[k][1];
        triangle.vertices[k].t[0] = corners[k][0] * 3 + 0.1f;
        triangle.vertices[k].t[1] = corners[k][1] * 3 + 0.1f;
    }
    triangles.push_back(triangle);
    const uint64_t cache = 2 * kTileBytes;
    const uint64_t threadMemory = 2 * kTileBytes;
    const uint64_t whole = kTiles * kTiles * kTileBytes;
    const Baked serial = bake(dir, triangles, cache, 1, threadMemory);
    for (int threads : {1, 4}) {
        const Baked baked = bake(dir, triangles, cache, threads, threadMemory);
        EXPECT_EQ(baked.pixels, serial.pixels) << threads << " threads";
        // the whole texture is drawn in one picture to be made smaller, and its tiles are not kept besides
        EXPECT_GE(baked.measured, whole);
        EXPECT_LT(baked.measured, whole + whole / 2) << threads << " threads";
    }
}

}  // namespace
