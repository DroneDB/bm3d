// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The tiles of the texture pyramid that do not fit in memory are spilled to the scratch file and read
// back. What a tile holds when it is read back is what was written (a JPEG of it, for an opaque tile),
// not the pixels it had, and which tile is spilled depends on the order the tiles were asked for in: the
// pixels the builder reads are the same whatever the number of threads that encode, decode and
// make the levels smaller, and the build does not stop when one thread has to wait for work behind it.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "build/build_workers.h"
#include "build/texpyramid.h"
#include "common/error.h"
#include "common/ordered_executor.h"
#include "io/image/image.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using bm3dtest::TempDir;

constexpr int kWidth = 2600;  // 3 x 3 tiles of 1024, the ones at the edges smaller
constexpr int kHeight = 2300;

std::vector<uint32_t> pixelsOf(const Image& image) {
    std::vector<uint32_t> pixels;
    for (int y = 0; y < image.height(); y++)
        pixels.insert(pixels.end(), image.scanLine(y), image.scanLine(y) + image.width());
    return pixels;
}

// A picture that a JPEG does not keep as it is, with an alpha of 255 or one that cuts out a diagonal
Image picture(bool cutout) {
    Image image(kWidth, kHeight);
    for (int y = 0; y < kHeight; y++)
        for (int x = 0; x < kWidth; x++) {
            const unsigned alpha = cutout && ((x + y) / 97) % 3 == 0 ? 0 : 255;
            image.scanLine(y)[x] = Image::rgba((x * 7 + y * 3) % 256, (x ^ y) % 256, (x * y / 50) % 256, alpha);
        }
    return image;
}

// The rectangles read from the atlas, which cross the tiles
struct Reads {
    std::vector<uint32_t> whole, middle, corner, level1;
};

// Gives the texture to the atlas whole, or its rows from the top as a decoder hands them
void giveTexture(TexAtlas& atlas, const Image& texture, bool inRows) {
    if (!inRows) {
        std::vector<Image> textures = {texture};
        atlas.addTextures(textures);
        return;
    }
    atlas.pyramids.resize(1);
    TileRowSink sink(atlas.pyramids[0], 0, &atlas);
    std::string error;
    ASSERT_TRUE(sink.begin(texture.width(), texture.height(), error)) << error;
    for (int y = 0; y < texture.height(); y++)
        std::copy(texture.scanLine(y), texture.scanLine(y) + texture.width(), sink.row(y));
    sink.end();
    atlas.checkSpills();
}

// Reads what the builder reads from a cache of `cache` bytes, on `threads` threads
Reads readTexture(const Image& texture, int threads, uint64_t cache, bool inRows) {
    TempDir dir;
    TexAtlas atlas;
    atlas.cache_max = cache;
    atlas.storage_prefix = bm3dtest::pathToUtf8(dir.file("tiles"));
    BuildWorkers workers(threads);
    atlas.executor = &workers.executor;
    atlas.budget = &workers.budget;
    giveTexture(atlas, texture, inRows);
    const bool spillsAll = cache == 1;
    EXPECT_EQ(atlas.ram.empty(), spillsAll) << "every tile is spilled, or none";

    Reads reads;
    reads.whole = pixelsOf(atlas.read(0, 0, 0, 0, kWidth, kHeight));
    reads.middle = pixelsOf(atlas.read(0, 0, 900, 700, 1200, 900));
    reads.corner = pixelsOf(atlas.read(0, 0, kWidth - 300, kHeight - 200, 300, 200));
    // the next level is made from the tiles read back, and spilled in its turn
    atlas.buildLevel(1, 0.5f);
    reads.level1 = pixelsOf(atlas.read(0, 1, 0, 0, atlas.width(0, 1), atlas.height(0, 1)));
    EXPECT_EQ(atlas.ram.empty(), spillsAll);
    return reads;
}

// Spills every tile (a cache that holds none), on `threads` threads, and reads what the builder reads
Reads readSpilled(const Image& texture, int threads) {
    return readTexture(texture, threads, 1, false);
}

TEST(TextureSpill, anOpaqueTileComesBackAsTheJpegThatWasWrittenAndNotAsItWas) {
    const Image texture = picture(false);
    const Reads reads = readSpilled(texture, 1);
    // the pyramid keeps a texture bottom row first
    const std::vector<uint32_t> original = pixelsOf(texture.mirrored());
    ASSERT_EQ(reads.whole.size(), original.size());
    EXPECT_NE(reads.whole, original) << "a JPEG is not lossless: the pixels are those it decodes to";
    size_t close = 0;
    for (size_t i = 0; i < original.size(); i++)
        close += (original[i] >> 24) == (reads.whole[i] >> 24) ? 1 : 0;
    EXPECT_EQ(close, original.size()) << "opaque stays opaque";
}

TEST(TextureSpill, aTileWithAnAlphaComesBackAsItWas) {
    const Image texture = picture(true);
    const Reads reads = readSpilled(texture, 1);
    EXPECT_EQ(reads.whole, pixelsOf(texture.mirrored()));
}

TEST(TextureSpill, thePixelsReadAreTheSameWhateverTheNumberOfThreads) {
    for (bool cutout : {false, true}) {
        const Image texture = picture(cutout);
        const Reads serial = readSpilled(texture, 1);
        // 2 threads is one worker, behind which the caller waits: the spills, the reads back and the
        // smaller level are a chain of tasks that each wait for the one before
        for (int threads : {2, 3, 8, 16}) {
            const Reads parallel = readSpilled(texture, threads);
            EXPECT_EQ(parallel.whole, serial.whole) << threads << " threads, cutout " << cutout;
            EXPECT_EQ(parallel.middle, serial.middle) << threads << " threads, cutout " << cutout;
            EXPECT_EQ(parallel.corner, serial.corner) << threads << " threads, cutout " << cutout;
            EXPECT_EQ(parallel.level1, serial.level1) << threads << " threads, cutout " << cutout;
        }
    }
}

// A texture read a row of tiles at a time (one too large to be whole in memory) has the tiles of the whole
// image, whether the cache holds them or spills them
TEST(TextureSpill, aTextureGivenInRowsHasTheTilesOfTheWholeImage) {
    for (bool cutout : {false, true}) {
        for (uint64_t cache : {uint64_t(1), uint64_t(1) << 30}) {
            const Image texture = picture(cutout);
            const Reads whole = readTexture(texture, 4, cache, false);
            const Reads rows = readTexture(texture, 4, cache, true);
            EXPECT_EQ(rows.whole, whole.whole) << "cache " << cache << ", cutout " << cutout;
            EXPECT_EQ(rows.middle, whole.middle) << "cache " << cache << ", cutout " << cutout;
            EXPECT_EQ(rows.corner, whole.corner) << "cache " << cache << ", cutout " << cutout;
            EXPECT_EQ(rows.level1, whole.level1) << "cache " << cache << ", cutout " << cutout;
            if (cache > 1) {
                EXPECT_EQ(rows.whole, pixelsOf(texture.mirrored())) << "cutout " << cutout;
            }
        }
    }
}

TEST(TextureSpill, aTileSpilledAndReadBackSeveralTimesIsReadBackFromTheSameBytes) {
    // a tile read back and evicted again is not written a second time: what a read gives does not
    // change from one read to the next
    const Image texture = picture(false);
    TempDir dir;
    TexAtlas atlas;
    atlas.cache_max = 1;
    atlas.storage_prefix = bm3dtest::pathToUtf8(dir.file("tiles"));
    OrderedExecutor executor(4);
    atlas.executor = &executor;
    std::vector<Image> textures = {texture};
    atlas.addTextures(textures);
    const std::vector<uint32_t> first = pixelsOf(atlas.read(0, 0, 100, 100, 1500, 1500));
    for (int i = 0; i < 5; i++)
        EXPECT_EQ(pixelsOf(atlas.read(0, 0, 100, 100, 1500, 1500)), first);
}

TEST(TextureSpill, aTileThatIsStillInMemoryIsReadAsItWasWhenItIsSpilledLater) {
    // a cache that holds some tiles: those it holds are read as they were, the ones it spilled as the JPEG
    // of them, and which is which is decided by the order of the reads, whichever thread ends first
    const Image texture = picture(false);
    std::vector<std::vector<uint32_t>> seen;
    for (int threads : {1, 2, 16}) {
        TempDir dir;
        TexAtlas atlas;
        atlas.cache_max = uint64_t(4) * 1024 * 1024 * 3;  // three tiles
        atlas.storage_prefix = bm3dtest::pathToUtf8(dir.file("tiles"));
        BuildWorkers workers(threads);
        atlas.executor = &workers.executor;
        atlas.budget = &workers.budget;
        std::vector<Image> textures = {texture};
        atlas.addTextures(textures);
        std::vector<uint32_t> all;
        for (int round = 0; round < 3; round++) {
            const std::vector<uint32_t> part = pixelsOf(atlas.read(0, 0, round * 300, round * 200, 1300, 1100));
            all.insert(all.end(), part.begin(), part.end());
        }
        seen.push_back(all);
    }
    EXPECT_EQ(seen[1], seen[0]);
    EXPECT_EQ(seen[2], seen[0]);
    // and the cache really held some tiles: what was read is neither all original nor all spilled
    const std::vector<uint32_t> original = pixelsOf(texture.mirrored());
    size_t same = 0;
    const std::vector<uint32_t> first = std::vector<uint32_t>(seen[0].begin(), seen[0].begin() + 1300 * 1100);
    for (int y = 0; y < 1100; y++)
        for (int x = 0; x < 1300; x++)
            same += first[size_t(y) * 1300 + size_t(x)] == original[size_t(y) * kWidth + size_t(x)] ? 1 : 0;
    EXPECT_GT(same, 0u);
    EXPECT_LT(same, size_t(1300) * 1100);
}

// What a read of each tile of the spilled texture gave (the mean of its pixels, or what it threw) and what
// the check of the spilled tiles says, when the scratch file takes no more than `maxSize` bytes
std::vector<std::string> readsFromAFullDisk(const Image& texture, uint64_t maxSize, int threads, uint64_t* written = nullptr) {
    TempDir dir;
    TexAtlas atlas;
    atlas.cache_max = 1;
    atlas.storage_prefix = bm3dtest::pathToUtf8(dir.file("tiles"));
    atlas.storage.setMaxSize(maxSize);
    BuildWorkers workers(threads);
    atlas.executor = &workers.executor;
    atlas.budget = &workers.budget;
    std::vector<Image> textures = {texture};
    atlas.addTextures(textures);

    std::vector<std::string> outcomes;
    const auto note = [&](const std::function<std::string()>& what) {
        try {
            outcomes.push_back(what());
        } catch (const ScratchError& e) {
            outcomes.push_back(std::string("scratch error: ") + e.what());
        }
    };
    for (int y = 0; y < kHeight; y += atlas.side)
        for (int x = 0; x < kWidth; x += atlas.side)
            note([&] {
                uint64_t sum = 0;
                for (uint32_t pixel : pixelsOf(atlas.read(0, 0, x, y, 100, 100)))
                    sum += pixel & 0xffffff;
                return std::to_string(sum);
            });
    note([&] {
        atlas.checkSpills();
        return std::string("every tile was written");
    });
    if (written)
        *written = atlas.storage.size();
    return outcomes;
}

TEST(TextureSpill, theTilesAFullDiskDoesNotTakeAreTheSameWhateverTheNumberOfThreads) {
    // tiles that are small and tiles that are large as JPEG images: the order they would be written in, if it
    // were the one the threads end them in, would be another
    Image texture = picture(false);
    for (int y = 0; y < kHeight; y++)
        for (int x = 0; x < kWidth; x++)
            if (((x / 1024) + (y / 1024)) % 2 == 0)
                texture.scanLine(y)[x] = Image::rgb(10, 20, 30);
    uint64_t whole = 0;
    const std::vector<std::string> good = readsFromAFullDisk(texture, uint64_t(1) << 40, 1, &whole);
    EXPECT_EQ(good.back(), "every tile was written");
    for (uint64_t maxSize : {whole / 2, whole * 3 / 4, whole - 1}) {
        const std::vector<std::string> serial = readsFromAFullDisk(texture, maxSize, 1);
        EXPECT_EQ(serial.front(), good.front()) << "the first tile was written";
        EXPECT_EQ(serial.back().compare(0, 14, "scratch error:"), 0) << serial.back();
        for (int round = 0; round < 5; round++)
            for (int threads : {2, 16})
                EXPECT_EQ(readsFromAFullDisk(texture, maxSize, threads), serial) << threads << " threads, " << maxSize << " bytes";
    }
}

TEST(TextureSpill, aTileThatCannotBeWrittenEndsTheReadingOfTheTexturesWhetherItIsReadBackOrNot) {
    TempDir dir;
    bm3dtest::writeBmp(dir.file("t.bmp"), bm3dtest::makeRaster(1500, 1500, 3, [](int band, int x, int y) { return double((x * 7 + y * 3 + band) % 256); }));
    for (int threads : {1, 16}) {
        TexAtlas atlas;
        atlas.cache_max = 1;
        atlas.storage_prefix = bm3dtest::pathToUtf8(dir.file("tiles" + std::to_string(threads)));
        atlas.storage.setMaxSize(10);
        BuildWorkers workers(threads);
        atlas.executor = &workers.executor;
        atlas.budget = &workers.budget;
        std::vector<LoadTexture> textures = {LoadTexture(bm3dtest::pathToUtf8(dir.file("t.bmp")))};
        EXPECT_THROW(atlas.addTextures(textures), ScratchError) << threads << " threads";
    }
}

TEST(TextureSpill, aReadOfTilesThatFailedEndsWithTheFirstOfThemThatItReads) {
    // the tile that failed long ago and the one that has not failed yet: whoever waits for both gets the first
    OrderedExecutor executor(2);
    TileRead read;
    read.width = read.height = 1;
    std::atomic<bool> go{false};
    const auto tileThatThrows = [&](const char* message, bool late) {
        TileUse use;
        use.tile.pixels = executor.submit([&go, message, late]() -> Image {
            while (late && !go)
                std::this_thread::yield();
            throw std::runtime_error(message);
        });
        use.x = use.y = use.sx = use.sy = 0;
        use.w = use.h = 1;
        read.uses.push_back(use);
    };
    tileThatThrows("first", false);
    executor.wait(read.uses[0].tile.pixels);
    tileThatThrows("second", true);
    std::vector<TaskHandle> after;
    read.addTasks(after);
    const auto reader = executor.submit([] { return 0; }, after);
    go = true;
    executor.wait(reader);
    try {
        reader.get();
        FAIL() << "it ran";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "first");
    }
}

// Counts what a stage tells of its work
class CountingProgress : public WorkProgress {
public:
    void expect(uint64_t units) override { expected += units; }
    void advance(uint64_t units) override { advanced += units; }
    uint64_t expected = 0, advanced = 0;
};

TEST(TextureReading, theBytesToldAreTheBytesOfTheFilesTwiceWhateverTheNumberOfThreads) {
    // each file is read twice (for the stretch of its samples and for the pyramid), so the work is twice the
    // bytes of the files, told as the readings end, in whatever order the threads end them
    TempDir dir;
    std::vector<LoadTexture> textures;
    uint64_t bytes = 0;
    for (int i = 0; i < 7; i++) {
        const int side = 20 + i * 150;
        const std::filesystem::path file = dir.file("t" + std::to_string(i) + ".bmp");
        bm3dtest::writeBmp(file, bm3dtest::makeRaster(side, side, 3, [](int band, int x, int y) { return double((x + y * 3 + band) % 256); }));
        textures.emplace_back(bm3dtest::pathToUtf8(file));
        bytes += std::filesystem::file_size(file);
    }
    for (int threads : {1, 3, 16}) {
        TempDir scratch;
        TexAtlas atlas;
        atlas.storage_prefix = bm3dtest::pathToUtf8(scratch.file("tiles"));
        OrderedExecutor executor(threads);
        atlas.executor = &executor;
        CountingProgress progress;
        std::vector<LoadTexture> mine = textures;
        ASSERT_TRUE(atlas.addTextures(mine, &progress));
        EXPECT_EQ(progress.expected, 2 * bytes) << threads << " threads";
        EXPECT_EQ(progress.advanced, 2 * bytes) << threads << " threads";
        // the sizes of the textures are set for the kd-tree
        for (size_t i = 0; i < mine.size(); i++)
            EXPECT_EQ(mine[i].width, uint32_t(20 + int(i) * 150)) << threads << " threads, texture " << i;
    }
}

}  // namespace
