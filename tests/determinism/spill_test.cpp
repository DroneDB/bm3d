// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A model whose texture does not fit in the memory the builder was given has its tiles spilled to disk,
// and the tiles of an opaque texture come back from a JPEG of them: what a node reads depends on the
// tiles the cache held at that moment, which is decided by the order they were asked for in. The file is
// the same whatever the number of threads builds it, spilling or not. A chunk that is not mapped when
// the node is saved (the memory of the chunks is a few hundred bytes here) is read again for the thread
// that compresses it.

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d_file.h"
#include "build/build_pipeline.h"
#include "build/build_settings.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;
using bm3d::detail::BuildPipeline;
using bm3d::detail::BuildSettings;
using bm3d::detail::Logger;

constexpr int kTextureSide = 2048;  // four tiles of 1024
constexpr int kGridCells = 60;      // 7200 triangles
const std::vector<int> kThreadCounts = {1, 2, 4, 16};

// The content hash of the model built with `ramMb` as the memory of the builder (a quarter of it is what
// the texture tiles and the chunks may keep mapped) on `threads` threads
std::string hashOf(const TempDir& dir, const std::string& input, int ramMb, int threads) {
    BuildSettings settings;
    settings.nodeFaces = 800;
    settings.ramBufferMb = ramMb;
    const fs::path out = dir.file("out-" + std::to_string(ramMb) + "-" + std::to_string(threads) + ".bm3d");
    const BuildPipeline pipeline(settings, Logger());
    pipeline.build(pathToUtf8(dir.file(input)), pathToUtf8(out), threads, {});
    return readBm3dFile(out).contentHash;
}

void writeOpaqueGrid(const TempDir& dir) {
    writeBmp(dir.file("texture.bmp"), makeRaster(kTextureSide, kTextureSide, 3, [](int band, int x, int y) {
                 return double((x * 7 + y * 13 + band * 50 + (x * y) / 997) % 256);
             }));
    writeGridModel(dir.path(), kGridCells, "texture.bmp");
}

// The same grid with a texture that cuts a diagonal out: its tiles are kept lossless
void writeCutoutGrid(const TempDir& dir) {
    writePng(dir.file("texture.png"), makeRaster(kTextureSide, kTextureSide, 4, [](int band, int x, int y) {
                 if (band == 4)
                     return ((x + y) / 301) % 3 == 0 ? 0.0 : 255.0;
                 return double((x * 7 + y * 13 + band * 50 + (x * y) / 997) % 256);
             }));
    writeTextFile(dir.file("grid.mtl"), "newmtl m\nKd 1 1 1\nmap_Kd texture.png\nmap_d texture.png\n");
}

TEST(SpillDeterminism, aModelThatSpillsAnOpaqueTextureIsTheSameOnEveryNumberOfThreads) {
    TempDir dir;
    writeOpaqueGrid(dir);
    // 32 MB of memory: the tiles that may stay are 8 MB, two of the sixteen of the pyramid
    const std::string whole = hashOf(dir, "grid.obj", 16000, 1);
    const std::string spilled = hashOf(dir, "grid.obj", 32, 1);
    EXPECT_NE(spilled, whole) << "the tiles read back are JPEGs: the textures differ from the ones that never left memory";
    for (int threads : kThreadCounts) {
        EXPECT_EQ(hashOf(dir, "grid.obj", 32, threads), spilled) << threads << " threads, spilling";
        EXPECT_EQ(hashOf(dir, "grid.obj", 16000, threads), whole) << threads << " threads, not spilling";
    }
}

TEST(SpillDeterminism, aModelThatSpillsATextureWithAnAlphaIsTheSameOnEveryNumberOfThreads) {
    TempDir dir;
    writeOpaqueGrid(dir);
    writeCutoutGrid(dir);
    const std::string whole = hashOf(dir, "grid.obj", 16000, 1);
    // the tiles of a cutout are lossless: spilling changes nothing but the order the work is done in
    for (int threads : kThreadCounts) {
        EXPECT_EQ(hashOf(dir, "grid.obj", 32, threads), whole) << threads << " threads";
        EXPECT_EQ(hashOf(dir, "grid.obj", 4, threads), whole) << threads << " threads, a cache of one tile";
    }
}

TEST(SpillDeterminism, aCacheThatHoldsLessThanATileIsTheSameOnEveryNumberOfThreads) {
    TempDir dir;
    writeOpaqueGrid(dir);
    // 4 MB of memory is a cache of 1 MB: every tile of 4 MB is spilled as soon as it is added
    const std::string spilled = hashOf(dir, "grid.obj", 4, 1);
    for (int threads : kThreadCounts)
        EXPECT_EQ(hashOf(dir, "grid.obj", 4, threads), spilled) << threads << " threads";
}

TEST(SpillDeterminism, nodesWhoseChunksAreNotMappedWhenTheyAreSavedAreTheSameOnEveryNumberOfThreads) {
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(120)));
    // 1 MB of memory: the chunks may keep 256 KB mapped, which is less than several nodes of 800 triangles
    const std::string whole = hashOf(dir, "wave.obj", 16000, 1);
    for (int threads : kThreadCounts)
        EXPECT_EQ(hashOf(dir, "wave.obj", 1, threads), whole) << threads << " threads";
}

// Textures that cannot be decoded: the build ends with the first of them in the order of the materials,
// whichever of them the threads get to first
TEST(SpillDeterminism, theTextureThatFailsToLoadIsTheFirstOneWhateverTheNumberOfThreads) {
    TempDir dir;
    std::string obj = "mtllib m.mtl\n";
    std::string mtl;
    for (int i = 0; i < 8; i++) {
        const std::string name = "texture" + std::to_string(i) + ".bmp";
        if (i == 3 || i == 6)
            writeTextFile(dir.file(name), "this is not an image");
        else
            writeBmp(dir.file(name), makeRaster(300, 300, 3, [i](int band, int x, int y) { return double((x + y * i + band) % 256); }));
        mtl += "newmtl m" + std::to_string(i) + "\nKd 1 1 1\nmap_Kd " + name + "\n";
        const int x = i * 2;
        obj += "v " + std::to_string(x) + " 0 0\nv " + std::to_string(x + 1) + " 0 0\nv " + std::to_string(x + 1) +
               " 1 0\nv " + std::to_string(x) + " 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nusemtl m" + std::to_string(i) + "\n";
        const int first = i * 4 + 1;
        obj += "f " + std::to_string(first) + "/" + std::to_string(first) + " " + std::to_string(first + 1) + "/" +
               std::to_string(first + 1) + " " + std::to_string(first + 2) + "/" + std::to_string(first + 2) + "\n";
        obj += "f " + std::to_string(first) + "/" + std::to_string(first) + " " + std::to_string(first + 2) + "/" +
               std::to_string(first + 2) + " " + std::to_string(first + 3) + "/" + std::to_string(first + 3) + "\n";
    }
    writeTextFile(dir.file("many.obj"), obj);
    writeTextFile(dir.file("m.mtl"), mtl);

    std::vector<std::string> messages;
    for (int threads : kThreadCounts) {
        BuildSettings settings;
        const BuildPipeline pipeline(settings, Logger());
        try {
            pipeline.build(pathToUtf8(dir.file("many.obj")), pathToUtf8(dir.file("out.bm3d")), threads, {});
            ADD_FAILURE() << "the build of " << threads << " threads succeeded";
        } catch (const std::exception& e) {
            messages.push_back(e.what());
        }
    }
    ASSERT_EQ(messages.size(), kThreadCounts.size());
    EXPECT_NE(messages[0].find("texture3.bmp"), std::string::npos) << messages[0];
    EXPECT_EQ(messages[0].find("texture6.bmp"), std::string::npos) << messages[0];
    for (const std::string& message : messages)
        EXPECT_EQ(message, messages[0]);
}

}  // namespace
