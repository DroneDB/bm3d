// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Which textures of a mesh are tiled: the triangles that use a texture cover more than four units
// of its texture space (more than four repeats of it). The area is added as the files are read, in
// double precision and in the order of the triangles.

#include <climits>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "io/mesh/meshloader.h"
#include "io/mesh/meshstream.h"
#include "io/mesh/texture_tiling.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

Triangle triangleOfCoordinates(int texture, float u0, float v0, float u1, float v1, float u2, float v2) {
    Triangle t = {};
    // three different places, so that the triangle is not degenerate
    t.vertices[1].v[0] = 1;
    t.vertices[2].v[1] = 1;
    const float uv[3][2] = {{u0, v0}, {u1, v1}, {u2, v2}};
    for (int k = 0; k < 3; k++) {
        t.vertices[k].t[0] = uv[k][0];
        t.vertices[k].t[1] = uv[k][1];
    }
    t.tex = texture;
    return t;
}

// Half of a square of the given side in texture space, at (u, v)
Triangle halfSquare(int texture, float side, float u = 0, float v = 0) {
    return triangleOfCoordinates(texture, u, v, u + side, v, u, v + side);
}

TextureTiling tilingOf(const std::vector<Triangle>& triangles, size_t textures = 1) {
    TextureTiling tiling;
    tiling.begin(0, textures);
    for (const Triangle& t : triangles)
        tiling.add(t);
    return tiling;
}

TEST(TextureTiling, aTotalAreaOfFourIsNotTiled) {
    // the two halves of a square of 2 x 2 repeats
    const TextureTiling tiling = tilingOf({halfSquare(0, 2), triangleOfCoordinates(0, 2, 2, 0, 2, 2, 0)});
    EXPECT_FALSE(tiling.tiled(0));
}

TEST(TextureTiling, aTotalAreaOverFourIsTiled) {
    const TextureTiling tiling = tilingOf(
        {halfSquare(0, 2), triangleOfCoordinates(0, 2, 2, 0, 2, 2, 0), halfSquare(0, 0.015625f)});
    EXPECT_TRUE(tiling.tiled(0));
}

TEST(TextureTiling, theAreaIsOfAllTheTrianglesOfTheTexture) {
    // none of three triangles of 1.445 is tiled, together they are; the texture of the other is not
    const TextureTiling tiling = tilingOf({halfSquare(0, 1.7f), halfSquare(0, 1.7f), halfSquare(1, 1.7f), halfSquare(0, 1.7f)}, 2);
    EXPECT_TRUE(tiling.tiled(0));
    EXPECT_FALSE(tiling.tiled(1));
}

TEST(TextureTiling, aShiftByWholeRepeatsDoesNotChangeTheArea) {
    const std::vector<Triangle> at = {halfSquare(0, 2), triangleOfCoordinates(0, 2, 2, 0, 2, 2, 0)};
    std::vector<Triangle> shifted;
    for (const Triangle& t : at) {
        Triangle s = t;
        for (auto& vertex : s.vertices) {
            vertex.t[0] += 37;
            vertex.t[1] -= 12;
        }
        shifted.push_back(s);
    }
    EXPECT_FALSE(tilingOf(shifted).tiled(0));
    shifted.push_back(halfSquare(0, 0.015625f, 5, -3));
    EXPECT_TRUE(tilingOf(shifted).tiled(0));
}

TEST(TextureTiling, theAreaDoesNotDependOnTheOrientation) {
    // the same triangle with its corners in the other order covers the same area, not minus it
    const TextureTiling tiling = tilingOf({triangleOfCoordinates(0, 0, 0, 0, 5, 5, 0), triangleOfCoordinates(0, 0, 0, 5, 0, 0, 5)});
    EXPECT_TRUE(tiling.tiled(0));
}

TEST(TextureTiling, theSumIsInDoublePrecision) {
    // an area of 4 and a triangle of 2^-32 more: a sum in single precision would still be 4
    const Triangle four = triangleOfCoordinates(0, 0, 0, 4, 0, 0, 2);
    const Triangle tiny = triangleOfCoordinates(0, 0, 0, 1.0f / (1 << 15), 0, 0, 1.0f / (1 << 16));
    EXPECT_FALSE(tilingOf({four}).tiled(0));
    EXPECT_TRUE(tilingOf({four, tiny}).tiled(0));
    EXPECT_TRUE(tilingOf({tiny, four}).tiled(0));
}

TEST(TextureTiling, aTriangleWithNoNumberAsCoordinateAddsNothing) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const TextureTiling tiling = tilingOf({triangleOfCoordinates(0, nan, 0, 1, 0, 0, 1), halfSquare(0, 2), halfSquare(0, 2), halfSquare(0, 1)});
    // the area of the others counts: 2 + 2 + 0.5
    EXPECT_TRUE(tiling.tiled(0));
    const TextureTiling few = tilingOf({triangleOfCoordinates(0, nan, 0, 1, 0, 0, 1), halfSquare(0, 2), halfSquare(0, 1)});
    EXPECT_FALSE(few.tiled(0)) << "not tiled, the triangle with no number is not an infinite area";
}

TEST(TextureTiling, aTriangleThatCoversAnInfiniteAreaTilesTheTexture) {
    const float inf = std::numeric_limits<float>::infinity();
    const TextureTiling tiling = tilingOf({triangleOfCoordinates(0, 0, 0, inf, 0, 0, 1)});
    EXPECT_TRUE(tiling.tiled(0));
    // and a number after it does not make it anything else
    const TextureTiling after = tilingOf({triangleOfCoordinates(0, 0, 0, inf, 0, 0, 1), halfSquare(0, 1)});
    EXPECT_TRUE(after.tiled(0));
}

TEST(TextureTiling, aTextureTheFileDoesNotHaveIsNotCountedAndMakesNothingGrow) {
    TextureTiling tiling;
    tiling.begin(3, 2);  // the textures 3 and 4
    tiling.add(halfSquare(2, 100));
    tiling.add(halfSquare(5, 100));
    tiling.add(halfSquare(-1, 100));
    tiling.add(halfSquare(INT_MAX, 100));
    tiling.add(halfSquare(INT_MIN, 100));
    for (size_t t = 0; t < 8; t++)
        EXPECT_FALSE(tiling.tiled(t)) << t;
    tiling.add(halfSquare(4, 100));
    EXPECT_TRUE(tiling.tiled(4));
    EXPECT_FALSE(tiling.tiled(3));
    EXPECT_FALSE(tiling.tiled(size_t(INT_MAX)));
}

// --- the stream ---------------------------------------------------------------------------------

// A loader that gives the triangles it was made with, whatever their texture numbers, and names
// `textures` textures
class FakeLoader : public MeshLoader {
public:
    FakeLoader(std::vector<Triangle> triangles, int textures) : triangles_(std::move(triangles)) {
        has_textures = true;
        for (int i = 0; i < textures; i++)
            texture_filenames.emplace_back("texture" + std::to_string(i) + ".png");
    }
    void setMaxMemory(uint64_t) override {}
    uint32_t getTriangles(uint32_t size, Triangle* out) override {
        uint32_t count = 0;
        for (; count < size && next_ < triangles_.size(); count++, next_++) {
            out[count] = triangles_[next_];
            if (out[count].tex >= 0 && out[count].tex < 1000000)
                out[count].tex += texOffset;  // the loaders count their textures from their offset
        }
        return count;
    }
    uint64_t vertexCount() const override { return 3 * triangles_.size(); }

private:
    std::vector<Triangle> triangles_;
    size_t next_ = 0;
};

TEST(TextureTilingStream, theTexturesOfEachFileAreMarkedAfterItIsRead) {
    TempDir dir;
    StreamSoup stream(dir.file("stream").string());
    stream.setMaxMemory(1 << 26);
    stream.has_textures = true;  // what Stream::load(paths) starts from
    // the first file draws its texture once, the second tiles its first and draws its second once
    FakeLoader first({halfSquare(0, 1)}, 1);
    FakeLoader second({halfSquare(0, 3), halfSquare(0, 3), halfSquare(1, 1)}, 2);
    stream.load(&first);
    stream.load(&second);
    ASSERT_EQ(stream.textures.size(), 3u);
    EXPECT_FALSE(stream.textures[0].tiled);
    EXPECT_TRUE(stream.textures[1].tiled);
    EXPECT_FALSE(stream.textures[2].tiled);
}

TEST(TextureTilingStream, aTextureNumberOutOfRangeCountsNoWhere) {
    TempDir dir;
    StreamSoup stream(dir.file("stream").string());
    stream.setMaxMemory(1 << 26);
    stream.has_textures = true;  // what Stream::load(paths) starts from
    // texture numbers a file does not have (a PLY file says its own): huge, negative, past the
    // textures it names
    FakeLoader loader({halfSquare(INT_MAX, 100), halfSquare(INT_MIN, 100), halfSquare(-7, 100), halfSquare(1000000, 100),
                       halfSquare(1, 100), halfSquare(0, 1)},
                      1);
    ASSERT_NO_THROW(stream.load(&loader));
    ASSERT_EQ(stream.textures.size(), 1u);
    EXPECT_FALSE(stream.textures[0].tiled);
}

TEST(TextureTilingStream, theTrianglesAStreamIsGivenLaterAreNotCounted) {
    TempDir dir;
    StreamSoup stream(dir.file("stream").string());
    stream.setMaxMemory(1 << 26);
    stream.has_textures = true;  // what Stream::load(paths) starts from
    FakeLoader first({halfSquare(0, 1)}, 1);
    stream.load(&first);
    // the triangles of a coarser level are pushed into the stream after the files: they are not
    // what the files draw
    for (int i = 0; i < 10; i++) {
        Triangle t = halfSquare(0, 100);
        t.vertices[2].v[2] = float(i + 1);
        stream.pushTriangle(t);
    }
    FakeLoader second({halfSquare(0, 1)}, 1);
    stream.load(&second);
    ASSERT_EQ(stream.textures.size(), 2u);
    EXPECT_FALSE(stream.textures[0].tiled);
    EXPECT_FALSE(stream.textures[1].tiled);
}

}  // namespace
