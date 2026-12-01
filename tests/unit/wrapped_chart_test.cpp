// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The pieces of texture a node repeats (a floor that repeats a small picture many times) are drawn
// at the full size of their repeats on a canvas that is then made smaller to the largest node
// texture. The packing makes the repeats smaller first: until the pieces that repeat their texture
// hold no more texels than a node texture, or are as small as they get.

#include <cmath>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "build/node_texture_baker.h"
#include "build/tmesh.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;
using namespace bm3d::detail;

constexpr int kTextureSide = 256;
constexpr int kMaxNodeTextureSide = 1024;
constexpr int64_t kMaxNodeTexels = int64_t(kMaxNodeTextureSide) * kMaxNodeTextureSide;
constexpr int kSmallestWrappedSide = 64;
constexpr int kLargestWrappedSide = 4096;

struct Baker {
    TempDir dir;
    std::vector<LoadTexture> textures;
    std::unique_ptr<NodeTextureBaker> baker;

    explicit Baker(int maxNodeTextureSide) {
        writeBmp(dir.file("texture.bmp"), makeRaster(kTextureSide, kTextureSide, 3, [](int band, int x, int y) {
                     return double((x * 7 + y * 13 + band * 50) % 256);
                 }));
        textures.emplace_back(dir.file("texture.bmp").string());
        NodeTextureBaker::Settings settings;
        settings.maxNodeTextureSide = maxNodeTextureSide;
        baker = std::make_unique<NodeTextureBaker>(settings, Logger());
        EXPECT_TRUE(baker->addTextures(textures));
        baker->beginLevel(0, 1.0f);
    }

    // The texture of a node of these triangles, as the builder makes it
    NodeTexture bake(std::vector<Triangle> triangles) {
        uint32_t size = uint32_t(triangles.size());
        Soup soup(triangles.data(), &size, size);
        TMesh mesh, split;
        mesh.load(soup, ColorSource::Vertices);
        split.copyFrom(mesh);
        VertexLayout layout;
        layout.texCoords = true;
        split.splitSeams(layout);
        return baker->bake(split, 0, false);
    }
};

Triangle triangle(float x, float y, const float (&uv)[3][2]) {
    Triangle t = {};
    const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    for (int k = 0; k < 3; k++) {
        t.vertices[k].v[0] = x + corners[k][0];
        t.vertices[k].v[1] = y + corners[k][1];
        t.vertices[k].t[0] = uv[k][0];
        t.vertices[k].t[1] = uv[k][1];
    }
    t.tex = 0;
    return t;
}

// A grid of cells x cells squares, its texture repeated `repeats` times along each side, the two
// triangles of a square apart from the next ones: all of one chart
std::vector<Triangle> repeatedGrid(int cells, float repeats) {
    std::vector<Triangle> triangles;
    for (int y = 0; y < cells; y++)
        for (int x = 0; x < cells; x++) {
            const float u0 = repeats * x / cells - 0.3f, u1 = repeats * (x + 1) / cells - 0.3f;
            const float v0 = repeats * y / cells + 0.1f, v1 = repeats * (y + 1) / cells + 0.1f;
            const float lower[3][2] = {{u0, v0}, {u1, v0}, {u0, v1}};
            const float upper[3][2] = {{u1, v1}, {u0, v1}, {u1, v0}};
            Triangle a = triangle(float(x), float(y), lower);
            Triangle b = triangle(float(x), float(y), upper);
            b.vertices[0].v[0] = float(x + 1);
            b.vertices[0].v[1] = float(y + 1);
            b.vertices[1].v[0] = float(x);
            b.vertices[1].v[1] = float(y + 1);
            b.vertices[2].v[0] = float(x + 1);
            b.vertices[2].v[1] = float(y);
            triangles.push_back(a);
            triangles.push_back(b);
        }
    return triangles;
}

// Triangles apart from each other, each over the edge of the texture: a chart of a repeat of its own
std::vector<Triangle> separateCharts(int count) {
    std::vector<Triangle> triangles;
    const float uv[3][2] = {{0.5f, 0.5f}, {1.5f, 0.5f}, {0.5f, 1.5f}};
    for (int i = 0; i < count; i++)
        triangles.push_back(triangle(3.0f * float(i), 0, uv));
    return triangles;
}

TEST(WrappedCharts, aFiftyRepeatSurfaceHoldsNoMoreTexelsThanANodeTexture) {
    Baker baker(kMaxNodeTextureSide);
    const NodeTexture node = baker.bake(repeatedGrid(8, 50));
    EXPECT_TRUE(node.wrappedTexels <= kMaxNodeTexels || node.wrappedSideLimit == kSmallestWrappedSide)
        << node.wrappedTexels << " texels at a side of " << node.wrappedSideLimit;
    EXPECT_GT(node.wrappedTexels, 0);
    EXPECT_LT(node.wrappedSideLimit, kLargestWrappedSide) << "made smaller, 4096 texels of a side hold 16 times what a node texture does";
    EXPECT_LE(std::max(node.image.width(), node.image.height()), kMaxNodeTextureSide);
}

// the next side, 2048 texels, holds four times what a node texture does
TEST(WrappedCharts, theRepeatsAreMadeNoSmallerThanTheyHaveTo) {
    Baker baker(kMaxNodeTextureSide);
    const NodeTexture node = baker.bake(repeatedGrid(8, 50));
    EXPECT_EQ(node.wrappedSideLimit, 1024);
    EXPECT_LE(node.wrappedTexels, kMaxNodeTexels);
}

TEST(WrappedCharts, aNodeWithoutALimitOfItsTextureKeepsTheRepeatsAtTheLargestSide) {
    Baker baker(0);
    const NodeTexture node = baker.bake(repeatedGrid(8, 50));
    EXPECT_EQ(node.wrappedSideLimit, kLargestWrappedSide);
    EXPECT_GT(node.wrappedTexels, kMaxNodeTexels);
}

TEST(WrappedCharts, aChartThatHoldsFewTexelsKeepsItsSize) {
    Baker baker(kMaxNodeTextureSide);
    const float uv[3][2] = {{0.5f, 0.5f}, {1.2f, 0.5f}, {0.5f, 1.2f}};
    const NodeTexture node = baker.bake({triangle(0, 0, uv)});
    EXPECT_EQ(node.wrappedSideLimit, kLargestWrappedSide);
    // 0.7 of a repeat of 256 texels and the texel more on each side
    EXPECT_LT(node.wrappedTexels, 200 * 200);
}

TEST(WrappedCharts, aNodeOfManyChartsThatRepeatBuildsAtTheSmallestSide) {
    Baker baker(kMaxNodeTextureSide);
    const NodeTexture node = baker.bake(separateCharts(300));
    EXPECT_EQ(node.wrappedSideLimit, kSmallestWrappedSide);
    EXPECT_GT(node.wrappedTexels, kMaxNodeTexels) << "at the smallest side they hold more, and are packed";
    EXPECT_LE(std::max(node.image.width(), node.image.height()), kMaxNodeTextureSide);
}

TEST(WrappedCharts, aNodeWithNoChartThatRepeatsHasNoSideLimit) {
    Baker baker(kMaxNodeTextureSide);
    const float uv[3][2] = {{0.1f, 0.1f}, {0.6f, 0.1f}, {0.1f, 0.6f}};
    const NodeTexture node = baker.bake({triangle(0, 0, uv)});
    EXPECT_EQ(node.wrappedTexels, 0);
    EXPECT_EQ(node.wrappedSideLimit, 0);
}

}  // namespace
