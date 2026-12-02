// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Faces whose texture coordinates are all on one point, or all on one line, use the texture as a
// colour picker (CAD exports do): they show the texel under that point. The node texture has to keep
// that colour through the downscaling to its stored size and the lossy WebP the builder stores it as,
// although such a piece of texture is only 1 or 2 texels wide and is packed next to the grey that the
// canvas is filled with, and next to texels of other colours when the texture is a palette of swatches
// one texel wide. A node of very many of them stays within a few node textures. The pieces of texture
// with texture area are cut and packed as before.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "build/build_settings.h"
#include "build/build_workers.h"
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

// The textures after the one of `pattern` (texture 0): palettes of 16 x 16 texels, each texel a swatch
// of one colour (see paletteIndex)
enum Palette { kChecker = 1, kColumns = 2, kRows = 3 };
constexpr int kPaletteSide = 16;

// 16 colours of high chroma, far apart in a*b*
constexpr int kPaletteColours[16][3] = {{230, 25, 75},  {60, 180, 75},  {255, 225, 25}, {0, 130, 200},
                                        {245, 130, 48}, {145, 30, 180}, {70, 240, 240}, {240, 50, 230},
                                        {210, 245, 60}, {0, 128, 128},  {170, 110, 40}, {128, 0, 0},
                                        {0, 0, 128},    {40, 90, 20},   {255, 0, 255},  {90, 40, 0}};

// The colour of texel (x, row) of a palette, the row counted from the bottom (v = 0): a different colour
// from each of its eight neighbours in kChecker, one colour for each column in kColumns and for each row
// in kRows
int paletteIndex(Palette palette, int x, int row) {
    switch (palette) {
        case kChecker: return (x + 3 * row) % 16;
        case kColumns: return x;
        case kRows: return row;
    }
    return 0;
}

std::array<double, 3> paletteColour(Palette palette, int x, int row) {
    const int *rgb = kPaletteColours[paletteIndex(palette, x, row)];
    return {double(rgb[0]), double(rgb[1]), double(rgb[2])};
}

struct Baker {
    TempDir dir;
    std::vector<LoadTexture> textures;
    std::unique_ptr<NodeTextureBaker> baker;
    TMesh mesh;

    // workers, when not null, are the threads and the memory budget of the baker
    explicit Baker(int maxNodeTextureSide, BuildWorkers *workers = nullptr) {
        writeBmp(dir.file("texture.bmp"), makeRaster(kTextureSide, kTextureSide, 3, pattern));
        textures.emplace_back(dir.file("texture.bmp").string());
        for (Palette palette : {kChecker, kColumns, kRows}) {
            const std::string name = "palette" + std::to_string(int(palette)) + ".bmp";
            writeBmp(dir.file(name), makeRaster(kPaletteSide, kPaletteSide, 3, [palette](int band, int x, int y) {
                         return paletteColour(palette, x, kPaletteSide - 1 - y)[band - 1];
                     }));
            textures.emplace_back(dir.file(name).string());
        }
        NodeTextureBaker::Settings settings;
        settings.maxNodeTextureSide = maxNodeTextureSide;
        if (workers) {
            settings.executor = &workers->executor;
            settings.budget = &workers->budget;
        }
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

Triangle triangle(float x, const float (&uv)[3][2], int texture = 0) {
    Triangle t = {};
    const float corners[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    for (int k = 0; k < 3; k++) {
        t.vertices[k].v[0] = x + corners[k][0];
        t.vertices[k].v[1] = corners[k][1];
        t.vertices[k].t[0] = uv[k][0];
        t.vertices[k].t[1] = uv[k][1];
    }
    t.tex = texture;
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

// The largest a*b* distance from `truth` (the picked colour) at the corners of the faces at x and along
// the segments between them, every eighth of their length: a line chart reads all the texels on its line
double worstAt(const Baker &baker, const Image &stored, float x,
               const std::array<double, 3> &truth = {double(kPick[0]), double(kPick[1]), double(kPick[2])}) {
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

// The next mipmap level of an image, as a viewer makes it: half the side, rounded down, each texel the
// mean of 2 x 2 (of the one row or column of a side of 1)
Image halved(const Image &image) {
    Image half(std::max(1, image.width() / 2), std::max(1, image.height() / 2));
    for (int y = 0; y < half.height(); y++)
        for (int x = 0; x < half.width(); x++) {
            unsigned sum[3] = {0, 0, 0}, count = 0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++) {
                    const int px = std::min(image.width() - 1, 2 * x + dx), py = std::min(image.height() - 1, 2 * y + dy);
                    const uint32_t texel = image.scanLine(py)[px];
                    sum[0] += (texel >> 16) & 0xff;
                    sum[1] += (texel >> 8) & 0xff;
                    sum[2] += texel & 0xff;
                    count++;
                }
            half.scanLine(y)[x] = Image::rgb((sum[0] + count / 2) / count, (sum[1] + count / 2) / count, (sum[2] + count / 2) / count);
        }
    return half;
}

// A flat chart of a palette: where its face is placed, the colour it picks, and whether it is a point
struct Pick {
    float x = 0;
    std::array<double, 3> colour = {0, 0, 0};
    bool point = false;
};

// The faces of flat charts that pick the colours of palettes, and what they pick
struct Picks {
    std::vector<Triangle> triangles;
    std::vector<Pick> picks;

    // A face whose corners are at these coordinates in texels of the palette, moved by whole repeats
    // (shiftU, shiftV), placed after the others
    void add(Palette palette, const float (&texels)[3][2], const std::array<double, 3> &colour, bool point,
             float shiftU = 0, float shiftV = 0) {
        const float x = 1000.0f + 4.0f * float(picks.size());
        float uv[3][2];
        for (int k = 0; k < 3; k++) {
            uv[k][0] = shiftU + texels[k][0] / kPaletteSide;
            uv[k][1] = shiftV + texels[k][1] / kPaletteSide;
        }
        triangles.push_back(triangle(x, uv, palette));
        picks.push_back({x, colour, point});
    }
    // A point chart on the centre of texel (x, row)
    void point(Palette palette, int x, int row, float shiftU = 0, float shiftV = 0) {
        const float at[3][2] = {{x + 0.5f, row + 0.5f}, {x + 0.5f, row + 0.5f}, {x + 0.5f, row + 0.5f}};
        add(palette, at, paletteColour(palette, x, row), true, shiftU, shiftV);
    }
    // A line chart along column x of kColumns, from the centre of its first texel to that of its last
    void column(int x) {
        const float at[3][2] = {{x + 0.5f, 0.5f}, {x + 0.5f, kPaletteSide - 0.5f}, {x + 0.5f, kPaletteSide / 2.0f}};
        add(kColumns, at, paletteColour(kColumns, x, 0), false);
    }
    // A line chart along row `row` of kRows, from the centre of its first texel to that of its last
    void row(int row) {
        const float at[3][2] = {{0.5f, row + 0.5f}, {kPaletteSide - 0.5f, row + 0.5f}, {kPaletteSide / 2.0f, row + 0.5f}};
        add(kRows, at, paletteColour(kRows, 0, row), false);
    }
};

// The worst a*b* distances of the flat charts from the colours they pick: in the node texture as it is
// baked, and stored as lossy WebP and decoded, at level 0 and, for the point charts, at the next mipmap
// level
struct Worst {
    double baked = 0;
    double points = 0;
    double pointsLevel1 = 0;
    double lines = 0;
};

Worst worstOf(const Baker &baker, const NodeTexture &node, const Picks &picks) {
    const Image stored = storedAndDecoded(node.image);
    const Image mip = halved(stored);
    Worst worst;
    for (const Pick &pick : picks.picks) {
        worst.baked = std::max(worst.baked, worstAt(baker, node.image, pick.x, pick.colour));
        double &lossy = pick.point ? worst.points : worst.lines;
        lossy = std::max(lossy, worstAt(baker, stored, pick.x, pick.colour));
        if (pick.point)
            worst.pointsLevel1 = std::max(worst.pointsLevel1, worstAt(baker, mip, pick.x, pick.colour));
    }
    return worst;
}

// The node texture as it is baked shows each flat chart in the colour it picks, to the rounding of the
// downscaling. Stored as lossy WebP, a point chart is within kMaxDeltaAb of it, also at the next mipmap
// level, where the gutter of TEXEL_MARGIN texels is two texels. A line chart is longer, and its gutter
// lies against more of the charts packed around it: at a quarter of the size the 8 x 8 colour blocks of
// WebP (16 x 16 texels) take in the saturated colours of unrelated charts packed next to it, which
// ring in its colour by up to 6.1 here (from the codec: the texture as baked is exact). A chart that was
// cut with the swatches beside the one it picks was 90 to 150 off.
constexpr double kMaxDeltaAbBaked = 0.5;
constexpr double kMaxDeltaAbLossyLines = 7.0;

void expectTheColoursPicked(const Baker &baker, const NodeTexture &node, const Picks &picks) {
    const Worst worst = worstOf(baker, node, picks);
    const std::string size = "node texture " + std::to_string(node.image.width()) + " x " + std::to_string(node.image.height());
    EXPECT_LE(worst.baked, kMaxDeltaAbBaked) << "as baked, " << size;
    EXPECT_LE(worst.points, kMaxDeltaAb) << "point charts, " << size;
    EXPECT_LE(worst.pointsLevel1, kMaxDeltaAb) << "point charts at the next mipmap level, " << size;
    EXPECT_LE(worst.lines, kMaxDeltaAbLossyLines) << "line charts, " << size;
}

// Point and line charts that pick swatches one texel wide out of palettes (MagicaVoxel and CAD exports
// use a palette of 256 x 1 texels), on the centres of their texels, among them those at the edges of the
// palette: the node texture keeps the colour each picks, and not that of the swatches beside it, through
// the downscaling and lossy WebP. A chart was cut with a texel more on each side, which its gutter
// repeated around it: the colours beside the swatch it picks.
TEST_P(FlatCharts, aChartThatPicksASwatchOfOneTexelKeepsItsColourAndNotThatOfTheSwatchesBesideIt) {
    Baker baker(GetParam());
    Picks picks;
    for (int x = 0; x < kPaletteSide; x++)
        picks.point(kChecker, x, (7 * x + 3) % kPaletteSide);
    for (int x : {0, 3, 7, 12, 15})
        picks.column(x);
    for (int row : {0, 5, 10, 15})
        picks.row(row);
    std::vector<Triangle> triangles = areaChart();
    triangles.insert(triangles.end(), picks.triangles.begin(), picks.triangles.end());
    expectTheColoursPicked(baker, baker.bake(triangles), picks);
}

// The same for flat charts outside the unit square: points moved by whole repeats of their palette, and
// lines that run over an edge of it, which are cut from the palette repeated as a tile
TEST_P(FlatCharts, aChartThatPicksASwatchOutsideTheUnitSquareKeepsItsColour) {
    Baker baker(GetParam());
    Picks picks;
    picks.point(kChecker, 5, 9, 3.0f, 0.0f);
    picks.point(kChecker, 1, 14, -2.0f, 1.0f);
    picks.point(kChecker, 14, 2, 1.0f, -3.0f);
    // a row from u = 0.75 to 1.25, and a column from v = 0.875 to 1.125
    const float acrossU[3][2] = {{12.0f, 6.5f}, {20.0f, 6.5f}, {16.0f, 6.5f}};
    picks.add(kRows, acrossU, paletteColour(kRows, 0, 6), false);
    const float acrossV[3][2] = {{9.5f, 14.0f}, {9.5f, 18.0f}, {9.5f, 16.0f}};
    picks.add(kColumns, acrossV, paletteColour(kColumns, 9, 0), false);
    std::vector<Triangle> triangles = areaChart();
    triangles.insert(triangles.end(), picks.triangles.begin(), picks.triangles.end());
    expectTheColoursPicked(baker, baker.bake(triangles), picks);
}

// A chart whose texture coordinates are on one line up to a millionth of the texture is flat, and gets a
// gutter; a long thin chart that is higher than that has texture area, and is cut as one. Each is alone in
// its node, along the centre of a row of the 512 texels of the texture, from u = 0.1 to 0.9.
TEST(FlatCharts, aChartIsFlatUpToAMillionthOfItsTextureAndNotAbove) {
    const float v = 256.5f / kTextureSide;
    auto heightOfNodeTexture = [v](float height) {
        Baker baker(1024);
        const float uv[3][2] = {{0.1f, v}, {0.9f, v}, {0.5f, v + height}};
        return baker.bake({triangle(0, uv)}).image.height();
    };
    // the row it is on, and TEXEL_MARGIN texels of gutter on each side
    EXPECT_EQ(heightOfNodeTexture(0.0f), 1 + 2 * TEXEL_MARGIN);
    EXPECT_EQ(heightOfNodeTexture(1e-7f), 1 + 2 * TEXEL_MARGIN);
    // its box (a hundredth of a texel high, or a fifth) and a texel more on each side, no gutter
    EXPECT_EQ(heightOfNodeTexture(2e-5f), 3);
    EXPECT_EQ(heightOfNodeTexture(4e-4f), 3);
}

// A node of very many point charts: each one's gutter takes at least 8 x 8 texels of the stored texture,
// so that past about 13000 in a node texture of 1024 they do not fit, and packing them with the gutters
// that each packing asks for only made the packing grow, to 2944 texels a side for 16384 charts (and up
// to 17536). They are packed without gutters instead, and the canvas stays within a few node textures;
// with fewer of them they keep their gutters.
struct ManyPoints {
    static constexpr int kMaxSide = 1024;
    BuildWorkers workers{1, uint64_t(1) << 30};
    Baker baker{kMaxSide, &workers};
    Picks picks;
    NodeTexture node;

    explicit ManyPoints(int count) {
        for (int i = 0; i < count; i++)
            picks.point(kChecker, i % kPaletteSide, i / kPaletteSide % kPaletteSide);
        node = baker.bake(picks.triangles);
    }
};

TEST(FlatCharts, aNodeOfVeryManyPointChartsIsPackedWithinAFewNodeTexturesWithoutGutters) {
    constexpr int kCharts = 16384;
    ManyPoints many(kCharts);
    // the canvas the node is drawn on and its copy, 4 bytes a texel, may take 4 times the texels of the
    // first square of the packing (1096 a side, more than the 1024 of the node texture); the reads of
    // the palette take a few kilobytes
    constexpr uint64_t kSmallestPackingSide = 1096;
    const uint64_t bound = 2 * 4 * 4 * kSmallestPackingSide * kSmallestPackingSide + (uint64_t(1) << 20);
    EXPECT_LE(many.workers.budget.peak(), bound);
    // without gutters: the node texture has about a texel for each chart
    EXPECT_LE(int64_t(many.node.image.width()) * many.node.image.height(), 2 * kCharts);
    // and the same again
    ManyPoints again(kCharts);
    ASSERT_EQ(again.node.image.width(), many.node.image.width());
    ASSERT_EQ(again.node.image.height(), many.node.image.height());
    for (int y = 0; y < many.node.image.height(); y++)
        ASSERT_TRUE(std::equal(again.node.image.scanLine(y), again.node.image.scanLine(y) + again.node.image.width(),
                               many.node.image.scanLine(y)));
    for (const Pick &pick : many.picks.picks)
        ASSERT_EQ(again.baker.uvsAt(pick.x), many.baker.uvsAt(pick.x));
}

TEST(FlatCharts, aNodeOfAThousandPointChartsKeepsTheirGutters) {
    ManyPoints many(1024);
    int other = 0;
    for (const Pick &pick : many.picks.picks) {
        const vcg::Point2f uv = many.baker.uvsAt(pick.x).at(0);
        const int x = int(uv[0] * many.node.image.width()), y = int((1.0f - uv[1]) * many.node.image.height());
        const uint32_t picked = Image::rgb(unsigned(pick.colour[0]), unsigned(pick.colour[1]), unsigned(pick.colour[2]));
        for (int dy = -TEXEL_MARGIN; dy <= TEXEL_MARGIN; dy++)
            for (int dx = -TEXEL_MARGIN; dx <= TEXEL_MARGIN; dx++) {
                const int px = std::clamp(x + dx, 0, many.node.image.width() - 1), py = std::clamp(y + dy, 0, many.node.image.height() - 1);
                other += many.node.image.scanLine(py)[px] != picked;
            }
    }
    EXPECT_EQ(other, 0) << "node texture " << many.node.image.width() << " x " << many.node.image.height();
}

}  // namespace
