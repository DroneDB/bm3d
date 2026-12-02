// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Faces whose texture coordinates are all on one point, or all on one line, use the texture as a
// colour picker (CAD exports do): they show the texel under that point. The node texture has to keep
// that colour through the downscaling to its stored size and the lossy WebP the builder stores it as,
// although such a piece of texture is only 2 or 3 texels wide and is packed next to the grey that the
// canvas is filled with. The pieces of texture with texture area are cut and packed as before.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "build/build_settings.h"
#include "build/node_texture_baker.h"
#include "build/texel_blanking.h"
#include "build/tmesh.h"
#include "io/image/webp_codec.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;
using namespace bm3d::detail;

constexpr int kTextureSide = 512;
// The colour of the texels between columns kPickFrom and kPickTo of the texture (a wall of OfficePlan
// that picks it out of a wood texture); the other texels are a pattern with no such colour
constexpr int kPick[3] = {171, 121, 75};
constexpr int kPickFrom = 300, kPickTo = 400;
constexpr float kPickU = 0.68f;  // a column of the picked colour

// The positions of the faces of each kind, apart along x, to find their vertices after the baking
constexpr float kAreaX = 0, kPointX = 100, kLineX = 200;

// band is 1 (red) to 3 (blue): the picked colour, and elsewhere a gradient whose texels differ
double pattern(int band, int x, int y) {
    if (x >= kPickFrom && x < kPickTo)
        return kPick[band - 1];
    return double(20 + x / 2 + y / 8 + band * 10);
}

struct Baker {
    TempDir dir;
    std::vector<LoadTexture> textures;
    std::unique_ptr<NodeTextureBaker> baker;
    TMesh mesh;

    explicit Baker(int maxNodeTextureSide) {
        writeBmp(dir.file("texture.bmp"), makeRaster(kTextureSide, kTextureSide, 3, pattern));
        textures.emplace_back(dir.file("texture.bmp").string());
        NodeTextureBaker::Settings settings;
        settings.maxNodeTextureSide = maxNodeTextureSide;
        baker = std::make_unique<NodeTextureBaker>(settings, Logger());
        EXPECT_TRUE(baker->addTextures(textures));
        baker->beginLevel(0, 1.0f);
    }

    // The texture of a node of these triangles, as the builder makes it; mesh keeps the triangles with
    // their texture coordinates in it
    NodeTexture bake(std::vector<Triangle> triangles) {
        uint32_t size = uint32_t(triangles.size());
        Soup soup(triangles.data(), &size, size);
        TMesh loaded;
        loaded.load(soup, ColorSource::Vertices);
        mesh.copyFrom(loaded);
        VertexLayout layout;
        layout.texCoords = true;
        mesh.splitSeams(layout);
        return baker->bake(mesh, 0, false);
    }

    // The texture coordinates in the node texture of the vertices placed from x to x + 1
    std::vector<vcg::Point2f> uvsAt(float x) const {
        std::vector<vcg::Point2f> uvs;
        for (const auto &vertex : mesh.vert)
            if (!vertex.IsD() && vertex.cP()[0] >= x && vertex.cP()[0] <= x + 1)
                uvs.push_back(vertex.cT().P());
        return uvs;
    }
};

Triangle triangle(float x, const float (&uv)[3][2]) {
    Triangle t = {};
    const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    for (int k = 0; k < 3; k++) {
        t.vertices[k].v[0] = x + corners[k][0];
        t.vertices[k].v[1] = corners[k][1];
        t.vertices[k].t[0] = uv[k][0];
        t.vertices[k].t[1] = uv[k][1];
    }
    t.tex = 0;
    return t;
}

// A chart with texture area: a large part of the patterned texels, left of the picked colour, as two
// triangles that share an edge
std::vector<Triangle> areaChart() {
    const float lower[3][2] = {{0.02f, 0.02f}, {0.45f, 0.02f}, {0.02f, 0.98f}};
    Triangle upper = triangle(kAreaX, lower);
    const float corners[3][3] = {{1, 1, 0}, {0, 1, 0}, {1, 0, 0}};
    const float uvs[3][2] = {{0.45f, 0.98f}, {0.02f, 0.98f}, {0.45f, 0.02f}};
    for (int k = 0; k < 3; k++) {
        upper.vertices[k].v[0] = kAreaX + corners[k][0];
        upper.vertices[k].v[1] = corners[k][1];
        upper.vertices[k].t[0] = uvs[k][0];
        upper.vertices[k].t[1] = uvs[k][1];
    }
    return {triangle(kAreaX, lower), upper};
}

// All three corners on one texel of the picked colour
Triangle pointChart() {
    const float uv[3][2] = {{kPickU, 0.5f}, {kPickU, 0.5f}, {kPickU, 0.5f}};
    return triangle(kPointX, uv);
}

// The three corners on one line of the picked colour, along v
Triangle lineChart() {
    const float uv[3][2] = {{kPickU, 0.3f}, {kPickU, 0.7f}, {kPickU, 0.5f}};
    return triangle(kLineX, uv);
}

// What the builder stores: the node texture as lossy WebP at the quality of a build, decoded
Image storedAndDecoded(const Image &image) {
    const std::vector<unsigned char> webp = WebpEncoder(BuildSettings().textureQuality).encode(image);
    Image decoded;
    std::string error;
    EXPECT_TRUE(WebpDecoder().decode(webp.data(), webp.size(), decoded, error)) << error;
    return decoded;
}

// The colour a viewer samples at a texture coordinate, bilinearly, at level 0 (row 0 is at the top, v = 1)
std::array<double, 3> sample(const Image &image, const vcg::Point2f &uv) {
    const double x = uv[0] * image.width() - 0.5, y = (1.0 - uv[1]) * image.height() - 0.5;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const double fx = x - x0, fy = y - y0;
    std::array<double, 3> rgb = {0, 0, 0};
    for (int dy = 0; dy < 2; dy++)
        for (int dx = 0; dx < 2; dx++) {
            const int px = std::clamp(x0 + dx, 0, image.width() - 1), py = std::clamp(y0 + dy, 0, image.height() - 1);
            const uint32_t texel = image.scanLine(py)[px];
            const double weight = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy);
            rgb[0] += weight * ((texel >> 16) & 0xff);
            rgb[1] += weight * ((texel >> 8) & 0xff);
            rgb[2] += weight * (texel & 0xff);
        }
    return rgb;
}

// CIELAB (D65) of an sRGB colour
std::array<double, 3> lab(const std::array<double, 3> &rgb) {
    double linear[3];
    for (int k = 0; k < 3; k++) {
        const double c = rgb[k] / 255.0;
        linear[k] = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    const double xyz[3] = {(0.4124 * linear[0] + 0.3576 * linear[1] + 0.1805 * linear[2]) / 0.95047,
                           0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2],
                           (0.0193 * linear[0] + 0.1192 * linear[1] + 0.9505 * linear[2]) / 1.08883};
    double f[3];
    for (int k = 0; k < 3; k++)
        f[k] = xyz[k] > 0.008856 ? std::cbrt(xyz[k]) : 7.787 * xyz[k] + 16.0 / 116.0;
    return {116 * f[1] - 16, 500 * (f[0] - f[1]), 200 * (f[1] - f[2])};
}

// The distance of two colours in the a*b* plane of CIELAB: their hue and chroma, not their lightness
double deltaAb(const std::array<double, 3> &rgb, const std::array<double, 3> &truth) {
    const auto a = lab(rgb), b = lab(truth);
    return std::hypot(a[1] - b[1], a[2] - b[2]);
}

// The largest a*b* distance from the picked colour at the corners of the faces at x and along the
// segments between them, every eighth of their length: a line chart reads all the texels on its line
double worstAt(const Baker &baker, const Image &stored, float x) {
    const std::array<double, 3> truth = {double(kPick[0]), double(kPick[1]), double(kPick[2])};
    const std::vector<vcg::Point2f> uvs = baker.uvsAt(x);
    EXPECT_FALSE(uvs.empty());
    double worst = 0;
    for (const vcg::Point2f &from : uvs)
        for (const vcg::Point2f &to : uvs)
            for (int step = 0; step <= 8; step++)
                worst = std::max(worst, deltaAb(sample(stored, from + (to - from) * (float(step) / 8.0f)), truth));
    return worst;
}

// The node textures as stored at their own size, and made 2 and 4 times smaller
class FlatCharts : public ::testing::TestWithParam<int> {};

// The most a*b* (the distance in the a*b* plane of CIELAB) may differ from the picked colour. What
// lossy WebP leaves of it is below 3 here, about what can be seen; the grey next to the chart took
// 10 to 28 off it, and the flat colour of the blanking up to 42 along the line.
constexpr double kMaxDeltaAb = 4.0;

TEST_P(FlatCharts, aPointOrLineChartKeepsTheColourItPicksThroughDownscalingAndLossyWebp) {
    Baker baker(GetParam());
    std::vector<Triangle> triangles = areaChart();
    triangles.push_back(pointChart());
    triangles.push_back(lineChart());
    const NodeTexture node = baker.bake(triangles);
    const Image stored = storedAndDecoded(node.image);
    EXPECT_LE(worstAt(baker, stored, kPointX), kMaxDeltaAb) << "point chart, node texture " << stored.width() << " x " << stored.height();
    EXPECT_LE(worstAt(baker, stored, kLineX), kMaxDeltaAb) << "line chart, node texture " << stored.width() << " x " << stored.height();
}

INSTANTIATE_TEST_SUITE_P(StoredSides, FlatCharts, ::testing::Values(1024, 256, 128));

// The texels of the stored texture that a viewer and the WebP colour samples read around a flat chart
// are its colour: TEXEL_MARGIN texels on each side of the texel of a point chart, whatever is packed
// next to it and although the blanking flattens the texels farther from the triangles
TEST(FlatCharts, theTexelsAroundAPointChartAreItsColour) {
    Baker baker(1024);
    std::vector<Triangle> triangles = areaChart();
    triangles.push_back(pointChart());
    const NodeTexture node = baker.bake(triangles);
    const vcg::Point2f uv = baker.uvsAt(kPointX).at(0);
    const int x = int(uv[0] * node.image.width()), y = std::min(node.image.height() - 1, int((1.0f - uv[1]) * node.image.height()));
    const uint32_t picked = Image::rgb(kPick[0], kPick[1], kPick[2]);
    int other = 0;
    for (int dy = -TEXEL_MARGIN; dy <= TEXEL_MARGIN; dy++)
        for (int dx = -TEXEL_MARGIN; dx <= TEXEL_MARGIN; dx++) {
            ASSERT_TRUE(x + dx >= 0 && y + dy >= 0 && x + dx < node.image.width() && y + dy < node.image.height());
            other += node.image.scanLine(y + dy)[x + dx] != picked;
        }
    EXPECT_EQ(other, 0) << "around " << x << ", " << y << " of " << node.image.width() << " x " << node.image.height();
}

// The chart with texture area is cut a texel wider than its box (0.02 to 0.45 and 0.02 to 0.98 of 512
// texels) and packed alone, with no gutter: the node texture is that rectangle, texel for texel
TEST(FlatCharts, aChartWithTextureAreaIsCutAndPackedAsBefore) {
    Baker baker(1024);
    const NodeTexture node = baker.bake(areaChart());
    const int left = int(std::floor(0.02f * kTextureSide)) - 1, right = int(std::ceil(0.45f * kTextureSide)) + 1;
    const int bottom = int(std::floor(0.02f * kTextureSide)) - 1, top = int(std::ceil(0.98f * kTextureSide)) + 1;
    ASSERT_EQ(node.image.width(), right - left);
    ASSERT_EQ(node.image.height(), top - bottom);
    // row 0 of the node texture is its top, v = 1; row 0 of the bitmap is v = 1 too
    int differing = 0;
    for (int y = 0; y < node.image.height(); y++)
        for (int x = 0; x < node.image.width(); x++) {
            const uint32_t texel = node.image.scanLine(y)[x];
            const int sx = left + x, sy = kTextureSide - top + y;
            for (int band = 0; band < 3; band++)
                differing += int((texel >> (16 - 8 * band)) & 0xff) != int(pattern(band + 1, sx, sy));
        }
    EXPECT_EQ(differing, 0);
}

}  // namespace
