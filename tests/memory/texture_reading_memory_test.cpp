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
#include "common/error.h"
#include "io/image/image_decoder.h"
#include "model_files.h"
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

#ifdef BM3D_WITH_TIFF
// Writes a TIFF whose header says that it has more pixels than a memory holds
void writeLyingTiff(const fs::path& file) {
    TiffSpec spec;
    spec.width = spec.height = 32;
    spec.bitsPerSample = 8;
    spec.samplesPerPixel = 3;
    spec.deflate = false;
    writeRawTiff(file, spec, std::vector<double>(32 * 32 * 3, 100));
    std::string bytes = readBinaryFile(file);
    const auto number = [&](size_t at, int size) {
        uint32_t value = 0;
        for (int k = 0; k < size; k++)
            value |= uint32_t(uint8_t(bytes[at + size_t(k)])) << (8 * k);
        return value;
    };
    ASSERT_EQ(bytes.substr(0, 2), "II");
    const size_t directory = number(4, 4);
    int patched = 0;
    for (uint32_t entry = 0; entry < number(directory, 2); entry++) {
        const size_t at = directory + 2 + 12 * size_t(entry);
        if (number(at, 2) != 256 && number(at, 2) != 257)  // ImageWidth and ImageLength
            continue;
        bytes[at + 2] = 4;  // a 32 bit number
        bytes[at + 3] = 0;
        for (int k = 0; k < 4; k++)
            bytes[at + 8 + size_t(k)] = char(k == 3 ? 0x00 : 0xff);
        patched++;
    }
    ASSERT_EQ(patched, 2);
    writeBinaryFile(file, bytes);
}

TEST(TextureReadingMemoryOfLies, aHeaderThatSaysMoreThanTheFileHasDoesNotLetTheOthersTakeMore) {
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int band, int x, int) { return double(band * 40 + x / 512); }));
    writeLyingTiff(dir.file("lie.tif"));
    if (HasFatalFailure())
        return;
    ImageCost cost;
    ASSERT_TRUE(measureImage(pathToUtf8(dir.file("lie.tif")), cost));
    ASSERT_GT(cost.pixels, uint64_t(1) << 40) << "the header is believed until the file is decoded";
    std::vector<LoadTexture> textures(kTextures, LoadTexture(pathToUtf8(dir.file("t.jpg"))));
    const Peaks honest = readTextures(dir, textures, kThreads, kCache);
    const Peaks serial = readTextures(dir, textures, 1, kCache);
    for (size_t place : {size_t(0), textures.size() / 2, textures.size()}) {
        std::vector<LoadTexture> mine = textures;
        mine.insert(mine.begin() + std::ptrdiff_t(place), LoadTexture(pathToUtf8(dir.file("lie.tif"))));
        TexAtlas atlas;
        atlas.cache_max = kCache;
        atlas.storage_prefix = pathToUtf8(dir.file("tiles"));
        BuildWorkers workers(kThreads, kThreadMemory);
        atlas.executor = &workers.executor;
        atlas.budget = &workers.budget;
        const uint64_t before = allocatedBytes();
        resetPeakAllocatedBytes();
        try {
            atlas.addTextures(mine);
            ADD_FAILURE() << "it was read";
        } catch (const Error& e) {
            EXPECT_NE(std::string(e.what()).find("lie.tif"), std::string::npos) << e.what();
        }
        EXPECT_LE(peakAllocatedBytes() - before, serial.measured + serial.measured / 4 + kThreads * kThreadMemory) << "at " << place;
        EXPECT_EQ(atlas.readingLimit, honest.limit) << "at " << place;
    }
}
#endif

// A PNG whose pixels take more than 2 GiB (more than a decoder that counts in 32 bit integers reads) is
// read a row of tiles at a time: the memory holds the cache and a row of tiles, not the texture
TEST(TextureReadingMemoryOfLargeTextures, aTextureOfMoreThan2GiBOfPixelsIsReadARowOfTilesAtATime) {
    TempDir dir;
    // black and white squares of 1000 pixels, one bit a pixel: a file of a few kilobytes
    const int width = 46341, height = 11586;
    const uint64_t pixels = uint64_t(4) * width * height;
    ASSERT_GT(pixels, uint64_t(1) << 31);
    const size_t rowBytes = (size_t(width) + 7) / 8;
    const auto white = [](int x, int y) { return (x / 1000 + y / 1000) % 2 == 1; };
    {
        std::vector<uint8_t> rows(rowBytes * height, 0);
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++)
                if (white(x, y))
                    rows[size_t(y) * rowBytes + size_t(x) / 8] |= uint8_t(0x80u >> (x % 8));
        PngSpec spec;
        spec.width = width;
        spec.height = height;
        spec.bitDepth = 1;
        writeRawPng(dir.file("large.png"), spec, rows);
    }
    std::vector<LoadTexture> textures = {LoadTexture(pathToUtf8(dir.file("large.png")))};
    TexAtlas atlas;
    atlas.cache_max = kCache;
    atlas.storage_prefix = pathToUtf8(dir.file("tiles"));
    BuildWorkers workers(kThreads, kThreadMemory);
    atlas.executor = &workers.executor;
    atlas.budget = &workers.budget;
    const uint64_t before = allocatedBytes();
    resetPeakAllocatedBytes();
    ASSERT_TRUE(atlas.addTextures(textures));
    const uint64_t measured = peakAllocatedBytes() - before;
    EXPECT_EQ(textures[0].width, uint32_t(width));
    EXPECT_EQ(textures[0].height, uint32_t(height));
    // a row of tiles, a tile being cut out of it, the cache and the tiles being spilled
    const uint64_t rowOfTiles = uint64_t(4) * width * atlas.side;
    const uint64_t tile = uint64_t(4) * atlas.side * atlas.side;
    EXPECT_GE(measured, rowOfTiles);
    EXPECT_LE(measured, rowOfTiles + 2 * tile + kCache + kThreads * kThreadMemory + (uint64_t(16) << 20));

    // the squares, far enough from their edges that the JPEG of a spilled tile does not blur them; the
    // pyramid keeps the bottom row first
    for (int y : {100, 5500, height - 100})
        for (int x : {100, 23500, width - 100}) {
            const Image square = atlas.read(0, 0, x - 32, height - 1 - y - 32, 64, 64);
            for (int j = 0; j < 64; j++)
                for (int i = 0; i < 64; i++) {
                    const int green = int((square.scanLine(j)[i] >> 8) & 0xff);
                    ASSERT_NEAR(green, white(x, y) ? 255 : 0, 8) << "at " << x << ", " << y;
                }
        }
}

TEST_P(TextureReadingMemory, oneTextureIsReadHoweverLittleMemoryThereIs) {
    TempDir dir;
    writeJpeg(dir.file("t.jpg"), makeRaster(kSide, kSide, 3, [](int, int, int) { return 90.0; }));
    writeJpeg(dir.file("mask.jpg"), makeRaster(kSide, kSide, 3, [](int, int, int) { return 255.0; }));
    const bool mask = GetParam() == Kind::Mask;
    const std::vector<LoadTexture> textures(3, LoadTexture(pathToUtf8(dir.file("t.jpg")), mask ? pathToUtf8(dir.file("mask.jpg")) : std::string()));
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
