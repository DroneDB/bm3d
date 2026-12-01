// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reading the textures of a model on several threads takes what it takes with one and a bounded amount
// more, however much smaller than their pixels the files are: a picture of one colour is a few kilobytes
// of JPEG, and tens of megabytes when it is read.

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "allocations.h"
#include "build/build_workers.h"
#include "build/texpyramid.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

constexpr int kSide = 2048;
constexpr uint64_t kPixels = uint64_t(4) * kSide * kSide;  // 16 MiB
constexpr int kTextures = 14;
constexpr uint64_t kCache = 4 * kPixels;
constexpr uint64_t kThreadMemory = uint64_t(8) << 20;
constexpr int kThreads = 8;

enum class Kind { Opaque, Mask };

class TextureReadingMemory : public ::testing::TestWithParam<Kind> {};

INSTANTIATE_TEST_SUITE_P(Kinds, TextureReadingMemory, ::testing::Values(Kind::Opaque, Kind::Mask),
                         [](const ::testing::TestParamInfo<Kind>& info) { return info.param == Kind::Opaque ? "opaque" : "mask"; });

struct Peaks {
    uint64_t measured = 0;  // what the program allocated
    uint64_t counted = 0;   // what the reading counted
    uint64_t limit = 0;
};

Peaks readTextures(const TempDir& dir, std::vector<LoadTexture> textures, int threads, uint64_t cache) {
    TexAtlas atlas;
    atlas.cache_max = cache;
    atlas.storage_prefix = pathToUtf8(dir.file("tiles"));
    BuildWorkers workers(threads, kThreadMemory);
    atlas.executor = &workers.executor;
    atlas.budget = &workers.budget;
    const uint64_t before = allocatedBytes();
    resetPeakAllocatedBytes();
    EXPECT_TRUE(atlas.addTextures(textures));
    Peaks peaks;
    peaks.measured = peakAllocatedBytes() - before;
    peaks.counted = atlas.readingPeak;
    peaks.limit = atlas.readingLimit;
    return peaks;
}

TEST_P(TextureReadingMemory, theTexturesInFlightAreHeldToTheirDecodedSize) {
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int band, int x, int) { return double(band * 40 + x / 512); }));
    writeJpeg(dir.file("mask.jpg"), makeRaster(kSide, kSide, 3, [](int, int x, int) { return x < 1000 ? 255.0 : 0.0; }));
    ASSERT_LT(fs::file_size(dir.file("t.jpg")) * 50, kPixels) << "the file says nothing of the size of its pixels";
    const bool mask = GetParam() == Kind::Mask;
    const std::vector<LoadTexture> textures(kTextures, LoadTexture(pathToUtf8(dir.file("t.jpg")), mask ? pathToUtf8(dir.file("mask.jpg")) : std::string()));

    const Peaks serial = readTextures(dir, textures, 1, kCache);
    const Peaks parallel = readTextures(dir, textures, kThreads, kCache);
    // the cache, and one texture (with its mask) that is read
    EXPECT_GE(serial.measured, kCache + kPixels);
    EXPECT_GT(parallel.counted, 0u);
    EXPECT_LE(parallel.counted, parallel.limit);
    // what it counts is what it takes, but for the tiles that are being spilled and a few small things
    const uint64_t budget = kThreads * kThreadMemory;
    EXPECT_LE(parallel.measured, serial.measured + serial.measured / 4 + budget);
    EXPECT_GT(parallel.measured, serial.measured + kPixels / 2) << "more than one was read at a time";
}

TEST_P(TextureReadingMemory, oneTextureIsReadHoweverLittleMemoryThereIs) {
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int, int, int) { return 90.0; }));
    const bool mask = GetParam() == Kind::Mask;
    const std::vector<LoadTexture> textures(3, LoadTexture(pathToUtf8(dir.file("t.jpg")), mask ? pathToUtf8(dir.file("t.jpg")) + "" : std::string()));
    const Peaks peaks = readTextures(dir, textures, kThreads, 1);
    EXPECT_GE(peaks.counted, kPixels);
}

#ifdef BM3D_WITH_TIFF
TEST(SampleCountingMemory, theStripsThatAreDecodedToCountTheSamplesAreHeldToTheBudget) {
    // a TIFF of 16 bit samples in one compressed strip: the file is small and the strip is the whole picture
    TempDir dir;
    TiffSpec spec;
    spec.width = spec.height = kSide;
    writeRawTiff(dir.file("t.tif"), spec, std::vector<double>(size_t(kSide) * kSide, 700));
    const uint64_t strip = uint64_t(2) * kSide * kSide;
    ASSERT_LT(fs::file_size(dir.file("t.tif")) * 50, strip);
    const std::vector<LoadTexture> textures(kTextures, LoadTexture(pathToUtf8(dir.file("t.tif"))));

    TexAtlas atlas;
    atlas.storage_prefix = pathToUtf8(dir.file("tiles"));
    BuildWorkers workers(kThreads, 2 * strip / kThreads + (uint64_t(1) << 20));
    atlas.executor = &workers.executor;
    atlas.budget = &workers.budget;
    const uint64_t before = allocatedBytes();
    uint64_t counting = 0;
    // the end of the first reading, when the samples of every file are counted
    class Progress : public WorkProgress {
    public:
        Progress(uint64_t before, uint64_t& counting) : before_(before), counting_(counting) {}
        void expect(uint64_t) override {}
        void advance(uint64_t) override {
            if (++told_ == kTextures)
                counting_ = peakAllocatedBytes() - before_;
        }

    private:
        uint64_t before_;
        uint64_t& counting_;
        int told_ = 0;
    } progress(before, counting);
    resetPeakAllocatedBytes();
    std::vector<LoadTexture> mine = textures;
    ASSERT_TRUE(atlas.addTextures(mine, &progress));
    EXPECT_GE(counting, strip);
    EXPECT_LE(counting, workers.budget.limit() + (uint64_t(8) << 20));
}
#endif

}  // namespace
