// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A node of small charts all over a texture reads many tiles of it. They are not all kept while its
// texture is drawn: with a cache that holds few of them, what the drawing takes stays within the cache and
// the budget of the threads, and the texture is the same as with a cache that holds them all.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <set>
#include <thread>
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

// The node of these triangles, split along its seams as the builder does before it makes its texture
std::unique_ptr<TMesh> meshOf(std::vector<Triangle> triangles) {
    uint32_t size = uint32_t(triangles.size());
    Soup soup(triangles.data(), &size, size);
    TMesh mesh;
    mesh.load(soup, ColorSource::Vertices);
    std::unique_ptr<TMesh> split(new TMesh);
    split->copyFrom(mesh);
    VertexLayout layout;
    layout.texCoords = true;
    split->splitSeams(layout);
    return split;
}

// The side of a square texture
int rowOf(const std::vector<uint32_t>& pixels) { return int(std::lround(std::sqrt(double(pixels.size())))); }

struct Baked {
    std::vector<uint32_t> pixels;
    uint64_t measured = 0;    // the most the program allocated while the node was drawn
    uint64_t budgetPeak = 0;
    uint64_t budgetLimit = 0;
};

// The texture of the node `mesh` of a texture that does not fit in a cache of `cache` bytes
Baked bake(const TempDir& dir, const std::vector<Triangle>& triangles, uint64_t cache, int threads, uint64_t threadMemory,
           int maxNodeTextureSide = 1024) {
    BuildWorkers workers(threads, threadMemory);
    NodeTextureBaker::Settings settings;
    settings.maxNodeTextureSide = maxNodeTextureSide;
    settings.maxMemory = cache;
    settings.scratchPrefix = pathToUtf8(dir.file("tiles"));
    settings.executor = &workers.executor;
    settings.budget = &workers.budget;
    NodeTextureBaker baker(settings, Logger());
    std::vector<LoadTexture> textures = {LoadTexture(pathToUtf8(dir.file("t.jpg")))};
    EXPECT_TRUE(baker.addTextures(textures));
    baker.beginLevel(0, 1.0f);

    const std::unique_ptr<TMesh> split = meshOf(triangles);
    Baked baked;
    const uint64_t before = allocatedBytes();
    resetPeakAllocatedBytes();
    const NodeTexture texture = baker.bake(*split, 0, false);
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

TEST(NodeDrawingMemory, planningNodesOfLargeChartsOnManyThreadsTakesLittle) {
    // charts over most of a texture of 6144 texels: a container of 8768 cells a side, 300 MB of them when each is
    // marked, and 140 MB when only those that the chart covers are
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int, int x, int) { return double(x % 200); }));
    NodeTextureBaker::Settings settings;
    settings.scratchPrefix = pathToUtf8(dir.file("tiles"));
    NodeTextureBaker baker(settings, Logger());
    std::vector<LoadTexture> textures = {LoadTexture(pathToUtf8(dir.file("t.jpg")))};
    ASSERT_TRUE(baker.addTextures(textures));
    baker.beginLevel(0, 1.0f);

    constexpr int kThreads = 8;
    std::vector<Triangle> triangles;
    for (int i = 0; i < 40; i++) {
        Triangle triangle = {};
        const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
        for (int k = 0; k < 3; k++) {
            triangle.vertices[k].v[0] = corners[k][0] + float(i);
            triangle.vertices[k].v[1] = corners[k][1];
            triangle.vertices[k].t[0] = 0.02f + corners[k][0] * (i == 0 ? 0.95f : 0.001f);
            triangle.vertices[k].t[1] = 0.02f + corners[k][1] * (i == 0 ? 0.95f : 0.001f);
        }
        triangle.tex = 0;
        triangles.push_back(triangle);
    }
    std::vector<std::unique_ptr<TMesh>> meshes;
    for (int i = 0; i < kThreads; i++) {
        meshes.push_back(meshOf(triangles));
        (void)i;
    }
    const uint64_t before = allocatedBytes();
    resetPeakAllocatedBytes();
    const bool resident = resetPeakResidentBytes();
    const uint64_t residentBefore = peakResidentBytes();
    std::vector<std::shared_ptr<const TexturePlan>> plans(kThreads);
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; i++)
        threads.emplace_back([&, i] { plans[size_t(i)] = baker.plan(*meshes[size_t(i)], 0, false, Logger()); });
    for (std::thread& thread : threads)
        thread.join();
    EXPECT_LT(peakAllocatedBytes() - before, uint64_t(8) << 20);
    if (resident) {
        EXPECT_LT(peakResidentBytes() - residentBefore, uint64_t(32) << 20);
    }
}

TEST(NodeDrawingMemory, aTextureOfAFewTexelsThatIsRepeatedAMillionTimesTakesWhatItsCanvasDoes) {
    for (int side : {1, 2}) {
        TempDir dir;
        writeBmp(dir.file("t.jpg"), makeRaster(side, side, 3, [](int band, int x, int y) { return double(40 * band + 100 * x + 50 * y); }));
        Triangle triangle = {};
        const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
        for (int k = 0; k < 3; k++) {
            triangle.vertices[k].v[0] = corners[k][0];
            triangle.vertices[k].v[1] = corners[k][1];
            for (int axis = 0; axis < 2; axis++)
                triangle.vertices[k].t[axis] = 0.25f + corners[k][axis] * 1100;
        }
        std::vector<uint32_t> serial;
        for (int threads : {1, 16}) {
            resetPeakResidentBytes();
            const Baked baked = bake(dir, {triangle}, 100 * kTileBytes, threads, 16 * kTileBytes, 0);
            const uint64_t canvas = uint64_t(4) * uint64_t(side * 1100 + 3) * uint64_t(side * 1100 + 3);
            // the canvas and its copy, the texels that are drawn (two bytes for each) and a little
            EXPECT_LT(baked.measured, 3 * canvas + (uint64_t(4) << 20)) << side << " texels, " << threads << " threads";
            if (serial.empty())
                serial = baked.pixels;
            EXPECT_EQ(baked.pixels, serial);
        }
        // the colours of the texture, repeated: the texels in the part that the triangle draws, whatever the one a repeat starts at
        std::set<uint32_t> colours;
        for (size_t y = 600 * size_t(side); y < 650 * size_t(side); y++)
            for (size_t x = 50; x < 100; x++)
                colours.insert(serial[y * size_t(rowOf(serial)) + x]);
        EXPECT_EQ(colours.size(), size_t(side * side));
    }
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
