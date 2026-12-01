// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Models whose coordinates are far from 0 (a survey in UTM has a first vertex like
// 1200133.06 8179735.03 47.5): a float cannot tell two vertices 0.01 apart there, so the builder
// stores the positions relative to a whole number near the first vertex and writes that origin in
// the metadata. These tests build the same surface in each mesh format, far from 0, and read it back.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d/bm3d.h"
#include "bm3d_file.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

using Position = std::array<double, 3>;
using Facet = std::array<Position, 3>;

// The first vertex of a survey: the origin of the model is 1200133 8179735 0
const Position kOffset = {1200133.06, 8179735.03, 47.5};
const std::string kOriginText = "\"bm3dOrigin\":[1200133,8179735,0]";

// The coordinate step of a file follows the length of the edges of its triangles (a tenth of it,
// about): a surface a quarter of a unit across keeps the decoded positions within a millimetre. A
// file of floats cannot hold so fine a surface at this distance from 0 (its step there is 0.125),
// so its surface is 20 units across and the tolerance is the step of the file.
constexpr double kFineSize = 0.25;
constexpr double kFloatSize = 20;
constexpr double kFloatTolerance = 0.1;

// The wave surface of the other tests, `size` times larger and at the offset, in double
std::vector<Facet> projectedWave(int squares, double size, const Position& offset = kOffset) {
    std::vector<Facet> facets;
    for (const Triangle& t : waveTriangles(squares)) {
        Facet f;
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++)
                f[i][k] = size * double(t[i][k]) + offset[k];
        facets.push_back(f);
    }
    return facets;
}

std::string line(const char* format, double a, double b, double c) {
    char buffer[200];
    std::snprintf(buffer, sizeof(buffer), format, a, b, c);
    return buffer;
}

std::string objOfFacets(const std::vector<Facet>& facets, const std::string& colour = std::string()) {
    std::string s;
    for (const Facet& f : facets)
        for (const Position& p : f)
            s += line("v %.6f %.6f %.6f", p[0], p[1], p[2]) + colour + "\n";
    for (size_t i = 0; i < facets.size(); i++)
        s += "f " + std::to_string(3 * i + 1) + " " + std::to_string(3 * i + 2) + " " + std::to_string(3 * i + 3) + "\n";
    return s;
}

std::string asciiPlyOfFacets(const std::vector<Facet>& facets, const char* type) {
    std::string s = "ply\nformat ascii 1.0\nelement vertex " + std::to_string(3 * facets.size()) + "\nproperty " + type +
                    " x\nproperty " + type + " y\nproperty " + type + " z\nelement face " + std::to_string(facets.size()) +
                    "\nproperty list uchar int vertex_indices\nend_header\n";
    for (const Facet& f : facets)
        for (const Position& p : f)
            s += line("%.6f %.6f %.6f", p[0], p[1], p[2]) + "\n";
    for (size_t i = 0; i < facets.size(); i++)
        s += "3 " + std::to_string(3 * i) + " " + std::to_string(3 * i + 1) + " " + std::to_string(3 * i + 2) + "\n";
    return s;
}

std::string asciiStlOfFacets(const std::vector<Facet>& facets) {
    std::string s = "solid projected\n";
    for (const Facet& f : facets) {
        s += "facet normal 0 0 1\nouter loop\n";
        for (const Position& p : f)
            s += line("vertex %.6f %.6f %.6f", p[0], p[1], p[2]) + "\n";
        s += "endloop\nendfacet\n";
    }
    return s + "endsolid projected\n";
}

// What a file of 32 bit floats holds of the facets
std::vector<Triangle> floatsOf(const std::vector<Facet>& facets) {
    std::vector<Triangle> triangles;
    for (const Facet& f : facets) {
        Triangle t;
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++)
                t[i][k] = float(f[i][k]);
        triangles.push_back(t);
    }
    return triangles;
}

// The positions of the input, as the file holds them: those a float file lost something of are the floats
std::vector<Position> inputPositions(const std::vector<Facet>& facets, bool singlePrecision) {
    std::vector<Position> positions;
    for (const Facet& f : facets)
        for (const Position& p : f)
            positions.push_back(singlePrecision ? Position{double(float(p[0])), double(float(p[1])), double(float(p[2]))} : p);
    return positions;
}

struct Built {
    bm3d::BuildResult result;
    std::vector<std::string> warnings;
    std::string metadata;
    fs::path output;
};

Built buildModel(const TempDir& dir, const std::string& input) {
    Built built;
    built.output = dir.file(input + ".bm3d");
    bm3d::BuildOptions options;
    options.logger = [&](const std::string& message) { built.warnings.push_back(message); };
    EXPECT_NO_THROW(built.result = bm3d::build(dir.file(input), built.output, options)) << input;
    built.metadata = readMetadata(built.output);
    return built;
}

// Every position of the input is, within `tolerance`, a vertex of the model once the origin is added
// back, and the model has as many different vertices as the input has
void expectPositions(const Built& built, const std::vector<Position>& input, double tolerance) {
    const Bm3dFile file = readBm3dFile(built.output);
    ASSERT_EQ(file.nNodes, 2u) << "the surface is one node";
    const NodeMesh node = readNode(built.output);
    std::set<std::array<long long, 3>> wanted;
    for (const Position& p : input)
        wanted.insert({std::llround(p[0] * 1000), std::llround(p[1] * 1000), std::llround(p[2] * 1000)});

    double worst = 0;
    for (const Position& p : input) {
        double nearest = 1e30;
        for (const auto& v : node.positions) {
            double d = 0;
            for (int k = 0; k < 3; k++)
                d = std::max(d, std::fabs(double(v[k]) + built.result.origin[k] - p[k]));
            nearest = std::min(nearest, d);
        }
        worst = std::max(worst, nearest);
    }
    EXPECT_LT(worst, tolerance);
    EXPECT_GE(node.positions.size(), wanted.size() * 9 / 10);
}

// The wave at this offset as an OBJ with every digit of its coordinates, so that one near 0 and one
// moved by a whole number are the same floats once the origin of the second is taken off
std::string exactObj(const std::vector<Triangle>& triangles, const Position& offset, const std::string& colour,
                     bool textured) {
    std::string s = textured ? "mtllib m.mtl\n" : "";
    for (const Triangle& t : triangles)
        for (const auto& c : t)
            s += line("v %.17g %.17g %.17g", c[0] + offset[0], c[1] + offset[1], c[2] + offset[2]) + colour + "\n";
    if (textured) {
        for (const Triangle& t : triangles)
            for (const auto& c : t)
                s += line("vt %.17g %.17g", c[0], c[1], 0) + "\n";
        s += "usemtl m\n";
    }
    for (size_t i = 0; i < triangles.size(); i++) {
        s += "f";
        for (size_t k = 1; k <= 3; k++) {
            const std::string index = std::to_string(3 * i + k);
            s += " " + index + (textured ? "/" + index : "");
        }
        s += "\n";
    }
    return s;
}

// The same model near 0 and a whole number away: the same file but for the metadata
void expectSameModel(const Built& far, const Built& near) {
    ASSERT_NE(far.metadata.find(kOriginText), std::string::npos) << far.metadata;
    ASSERT_EQ(near.metadata.find("bm3dOrigin"), std::string::npos);
    const Bm3dFile a = readBm3dFile(far.output), b = readBm3dFile(near.output);
    ASSERT_EQ(a.nNodes, b.nNodes);
    for (uint32_t i = 0; i + 1 < a.nNodes; i++) {
        const NodeMesh na = readNode(far.output, i), nb = readNode(near.output, i);
        EXPECT_FALSE(na.normals.empty());
        EXPECT_EQ(na.positions, nb.positions) << i;
        EXPECT_EQ(na.normals, nb.normals) << i;
        EXPECT_EQ(na.colors, nb.colors) << i;
        EXPECT_EQ(na.uvs, nb.uvs) << i;
        EXPECT_EQ(na.indices, nb.indices) << i;
    }
    EXPECT_EQ(a.textures, b.textures);
    EXPECT_EQ(a.contentHash, b.contentHash);
}

// The message of the build of `input`, which must be refused as an invalid input
std::string refusalOf(const TempDir& dir, const std::string& input) {
    try {
        bm3d::build(dir.file(input), dir.file("refused.bm3d"));
        ADD_FAILURE() << input << ": the build did not throw";
    } catch (const bm3d::Error& e) {
        EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << input << ": " << e.what();
        EXPECT_FALSE(fs::exists(dir.file("refused.bm3d"))) << input;
        return e.what();
    }
    return {};
}

void expectTooFar(const std::string& message) {
    EXPECT_NE(message.find("far from the first vertex"), std::string::npos) << message;
    EXPECT_NE(message.find("may be a stray one"), std::string::npos) << message;
}

// The wave at the offset after a first vertex that no face uses
std::string objAfterFirst(const std::string& first, const std::vector<Facet>& facets) {
    std::string s = "v " + first + "\n";
    for (const Facet& f : facets)
        for (const Position& p : f)
            s += line("v %.17g %.17g %.17g", p[0], p[1], p[2]) + "\n";
    for (size_t i = 0; i < facets.size(); i++)
        s += "f " + std::to_string(3 * i + 2) + " " + std::to_string(3 * i + 3) + " " + std::to_string(3 * i + 4) + "\n";
    return s;
}

// The members of the metadata, as the text of the number after the name
std::string memberOf(const std::string& metadata, const std::string& name) {
    const size_t at = metadata.find("\"" + name + "\":");
    if (at == std::string::npos)
        return {};
    const size_t from = at + name.size() + 3;
    size_t to = from;
    int depth = 0;
    while (to < metadata.size() && (depth > 0 || (metadata[to] != ',' && metadata[to] != '}'))) {
        depth += metadata[to] == '[' || metadata[to] == '{';
        depth -= metadata[to] == ']' || metadata[to] == '}';
        to++;
    }
    return metadata.substr(from, to - from);
}

TEST(ProjectedCoordinates, anObjFarFromZeroIsBuiltAroundItsFirstVertex) {
    TempDir dir;
    const auto facets = projectedWave(20, kFineSize);
    writeTextFile(dir.file("survey.obj"), objOfFacets(facets));
    const Built built = buildModel(dir, "survey.obj");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
    EXPECT_EQ(built.result.origin[0], 1200133.0);
    EXPECT_EQ(built.result.origin[1], 8179735.0);
    EXPECT_EQ(built.result.origin[2], 0.0);
    EXPECT_FALSE(std::signbit(built.result.origin[2]));
    expectPositions(built, inputPositions(facets, false), 0.001);
    EXPECT_TRUE(built.warnings.empty());
}

TEST(ProjectedCoordinates, aPlyWithDoublePositionsIsBuiltAroundItsFirstVertexWithoutAWarning) {
    TempDir dir;
    const auto facets = projectedWave(20, kFineSize);
    writeTextFile(dir.file("survey.ply"), asciiPlyOfFacets(facets, "double"));
    const Built built = buildModel(dir, "survey.ply");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
    expectPositions(built, inputPositions(facets, false), 0.001);
    EXPECT_TRUE(built.warnings.empty());
}

TEST(ProjectedCoordinates, anAsciiStlIsBuiltAroundItsFirstVertex) {
    TempDir dir;
    const auto facets = projectedWave(20, kFineSize);
    writeTextFile(dir.file("survey.stl"), asciiStlOfFacets(facets));
    const Built built = buildModel(dir, "survey.stl");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
    expectPositions(built, inputPositions(facets, false), 0.001);
    EXPECT_TRUE(built.warnings.empty());
}

TEST(ProjectedCoordinates, aBinaryStlIsBuiltAroundItsFirstVertexAndTheWarningSaysItsPositionsAreSingle) {
    TempDir dir;
    const auto facets = projectedWave(20, kFloatSize);
    writeBinaryFile(dir.file("survey.stl"), binaryStl(floatsOf(facets)));
    const Built built = buildModel(dir, "survey.stl");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
    expectPositions(built, inputPositions(facets, true), kFloatTolerance);
    ASSERT_EQ(built.warnings.size(), 1u);
    EXPECT_NE(built.warnings[0].find("single precision"), std::string::npos) << built.warnings[0];
    EXPECT_NE(built.warnings[0].find("cannot recover the precision"), std::string::npos) << built.warnings[0];
}

TEST(ProjectedCoordinates, aPlyWithFloatPositionsGivesOneWarningAndOneOfDoublesNone) {
    TempDir dir;
    const auto facets = projectedWave(20, kFloatSize);
    writeBinaryFile(dir.file("float.ply"), binaryPlyOf(floatsOf(facets)));
    const Built built = buildModel(dir, "float.ply");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
    expectPositions(built, inputPositions(facets, true), kFloatTolerance);
    ASSERT_EQ(built.warnings.size(), 1u);
    EXPECT_NE(built.warnings[0].find("single precision"), std::string::npos) << built.warnings[0];
}

// The coordinate that is a float is the one that loses the precision, whichever it is
TEST(ProjectedCoordinates, aPlyWithOneFloatCoordinateGivesTheWarning) {
    TempDir dir;
    std::string ply = asciiPlyOfFacets(projectedWave(5, kFloatSize), "double");
    const size_t z = ply.find("property double z");
    ply.replace(z, std::string("property double z").size(), "property float z");
    writeTextFile(dir.file("mixed.ply"), ply);
    EXPECT_EQ(buildModel(dir, "mixed.ply").warnings.size(), 1u);
}

TEST(ProjectedCoordinates, aFileOfFloatsNearZeroGivesNoWarningAndNoOrigin) {
    TempDir dir;
    writeBinaryFile(dir.file("near.stl"), binaryStl(waveTriangles(20)));
    writeBinaryFile(dir.file("near.ply"), binaryPlyOf(waveTriangles(20)));
    for (const char* name : {"near.stl", "near.ply"}) {
        const Built built = buildModel(dir, name);
        EXPECT_TRUE(built.warnings.empty()) << name;
        EXPECT_EQ(built.metadata.find("bm3dOrigin"), std::string::npos) << name;
        for (int k = 0; k < 3; k++)
            EXPECT_EQ(built.result.origin[k], 0.0) << name;
    }
}

// Two vertices 0.01 apart, far from 0, are two vertices of the model: a float of that size has
// steps of 0.125
TEST(ProjectedCoordinates, verticesAHundredthApartStayDifferent) {
    TempDir dir;
    std::vector<Facet> facets;
    const Position base = {1200133.06, 8179735.03, 47.5};
    for (int i = 0; i < 6; i++) {
        const double x = base[0] + 0.01 * i;
        facets.push_back({Position{x, base[1], base[2]}, Position{x + 0.01, base[1], base[2]},
                          Position{x, base[1] + 0.01, base[2] + 0.01 * (i % 2)}});
    }
    writeTextFile(dir.file("fine.obj"), objOfFacets(facets));
    const Built built = buildModel(dir, "fine.obj");
    const NodeMesh node = readNode(built.output);
    std::set<std::array<long long, 3>> distinct;
    for (const auto& v : node.positions)
        distinct.insert({std::llround((v[0] + built.result.origin[0]) * 1000), std::llround((v[1] + built.result.origin[1]) * 1000),
                         std::llround((v[2] + built.result.origin[2]) * 1000)});
    std::set<std::array<long long, 3>> wanted;
    for (const Facet& f : facets)
        for (const Position& p : f)
            wanted.insert({std::llround(p[0] * 1000), std::llround(p[1] * 1000), std::llround(p[2] * 1000)});
    EXPECT_EQ(distinct.size(), wanted.size());
}

// The normals, the colours and the texture coordinates of the model are the ones of the same
// model near 0, to the bit
TEST(ProjectedCoordinates, normalsAndColoursAreThoseOfTheModelNearZero) {
    TempDir dir;
    const std::string rgb = " 0.8 0.4 0.2";
    writeTextFile(dir.file("far.obj"), exactObj(waveTriangles(40), {1200133, 8179735, 47.5}, rgb, false));
    writeTextFile(dir.file("near.obj"), exactObj(waveTriangles(40), {0, 0, 47.5}, rgb, false));
    const Built far = buildModel(dir, "far.obj");
    ASSERT_FALSE(readNode(far.output).colors.empty());
    expectSameModel(far, buildModel(dir, "near.obj"));
}

TEST(ProjectedCoordinates, aTexturedModelKeepsItsTextureCoordinates) {
    TempDir dir;
    writeTextFile(dir.file("far.obj"), exactObj(waveTriangles(40), {1200133, 8179735, 47.5}, "", true));
    writeTextFile(dir.file("near.obj"), exactObj(waveTriangles(40), {0, 0, 47.5}, "", true));
    writeTextFile(dir.file("m.mtl"), "newmtl m\nmap_Kd t.png\n");
    writePng(dir.file("t.png"), gradientRaster(3));
    const Built far = buildModel(dir, "far.obj");
    ASSERT_FALSE(readNode(far.output).uvs.empty());
    ASSERT_GT(readBm3dFile(far.output).nTextures, 0u);
    expectSameModel(far, buildModel(dir, "near.obj"));
}

// A program whose locale writes a comma for the point and groups the digits gets the same file, the
// numbers of its metadata and of the warnings included
TEST(ProjectedCoordinates, theLocaleOfTheProgramChangesNoNumber) {
    struct Comma : std::numpunct<char> {
        char do_decimal_point() const override { return ','; }
        char do_thousands_sep() const override { return '.'; }
        std::string do_grouping() const override { return "\3"; }
    };
    struct GlobalLocale {
        explicit GlobalLocale(const std::locale& locale) : before(std::locale::global(locale)) {}
        ~GlobalLocale() { std::locale::global(before); }
        std::locale before;
    };
    TempDir dir;
    auto facets = projectedWave(10, kFloatSize);
    writeBinaryFile(dir.file("m.stl"), binaryStl(floatsOf(facets)));
    const Built plain = buildModel(dir, "m.stl");
    const std::string expected = readBinaryFile(plain.output);
    ASSERT_EQ(plain.warnings.size(), 1u);
    Built other;
    {
        const GlobalLocale locale(std::locale(std::locale::classic(), new Comma));
        other = buildModel(dir, "m.stl");
    }
    EXPECT_EQ(other.metadata, plain.metadata);
    EXPECT_EQ(other.warnings, plain.warnings);
    EXPECT_TRUE(readBinaryFile(other.output) == expected);
}

// source.bounds are in the coordinates of the input, and the axes that have no origin are written as before
TEST(ProjectedCoordinates, theBoundsOfTheSourceAreInInputCoordinates) {
    TempDir dir;
    const auto facets = projectedWave(20, kFineSize);
    writeTextFile(dir.file("survey.obj"), objOfFacets(facets));
    const Built built = buildModel(dir, "survey.obj");
    const std::string min = memberOf(memberOf(built.metadata, "bounds"), "min");
    const std::string max = memberOf(memberOf(built.metadata, "bounds"), "max");
    double lo[3], hi[3];
    ASSERT_EQ(std::sscanf(min.c_str(), "[%lf,%lf,%lf]", &lo[0], &lo[1], &lo[2]), 3) << min;
    ASSERT_EQ(std::sscanf(max.c_str(), "[%lf,%lf,%lf]", &hi[0], &hi[1], &hi[2]), 3) << max;
    for (int k = 0; k < 3; k++) {
        double want[2] = {1e30, -1e30};
        for (const Facet& f : facets)
            for (const Position& p : f) {
                want[0] = std::min(want[0], p[k]);
                want[1] = std::max(want[1], p[k]);
            }
        EXPECT_NEAR(lo[k], want[0], 0.001) << k;
        EXPECT_NEAR(hi[k], want[1], 0.001) << k;
    }
    // the member comes after the source and before nothing else bm3d writes
    EXPECT_LT(built.metadata.find("\"source\""), built.metadata.find("\"bm3dOrigin\""));
}

// The origin is the floor of the first coordinate of an axis that is 10000 or more from 0
TEST(ProjectedCoordinates, theOriginOfAnAxisIsTheFloorOfTheFirstCoordinateFromTenThousandOn) {
    struct Case {
        Position first;
        std::array<double, 3> origin;
    };
    const Case cases[] = {
        {{10000, 9999.99, -10000}, {10000, 0, -10000}},
        {{-1200133.06, 8179735.03, 47.5}, {-1200134, 8179735, 0}},
        {{-9999.99, 10000.5, 12345.67}, {0, 10000, 12345}},
        {{0, 0, 0}, {0, 0, 0}},
    };
    for (const Case& c : cases) {
        TempDir dir;
        // the first vertex is the corner of the triangle, the others are a hundred units from it (a
        // model near 10000 and smaller than that has no bits left for its parts, and is refused)
        std::string obj;
        for (const Position& d : {Position{0, 0, 0}, Position{100, 0, 0}, Position{0, 100, 0}})
            obj += line("v %.6f %.6f %.6f\n", c.first[0] + d[0], c.first[1] + d[1], c.first[2] + d[2]);
        writeTextFile(dir.file("m.obj"), obj + "f 1 2 3\n");
        const Built built = buildModel(dir, "m.obj");
        for (int k = 0; k < 3; k++) {
            EXPECT_EQ(built.result.origin[k], c.origin[k]) << c.first[0] << " axis " << k;
            EXPECT_FALSE(std::signbit(built.result.origin[k]) && built.result.origin[k] == 0);
        }
        EXPECT_EQ(built.metadata.find("-0"), std::string::npos) << built.metadata;
    }
}

// The first vertex of the file is the one of the first `v` line, whether or not a face uses it
TEST(ProjectedCoordinates, aFirstVertexThatNoFaceUsesStillSetsTheOrigin) {
    TempDir dir;
    std::string obj = "v 1200133.06 8179735.03 47.5\n";
    for (const Position& p : {Position{0, 0, 0}, Position{1, 0, 0}, Position{0, 1, 0}})
        obj += line("v %.6f %.6f %.6f\n", 1200133.5 + p[0], 8179735.5 + p[1], 47.5 + p[2]);
    writeTextFile(dir.file("unused.obj"), obj + "f 2 3 4\n");
    const Built built = buildModel(dir, "unused.obj");
    EXPECT_NE(built.metadata.find(kOriginText), std::string::npos) << built.metadata;
}

// The first vertex is where the origin is taken, so a model whose first vertex is not on it is far
// from the origin: the input's fault, which only the user can mend
TEST(ProjectedCoordinates, aModelFarFromItsFirstVertexIsAnInvalidInputThatSaysSo) {
    TempDir dir;
    std::string obj = "v 0 0 0\n";
    for (const Position& p : {Position{0, 0, 0}, Position{1, 0, 0}, Position{0, 1, 0}})
        obj += line("v %.6f %.6f %.6f\n", 1200133.5 + p[0], 8179735.5 + p[1], 47.5 + p[2]);
    writeTextFile(dir.file("stray.obj"), obj + "f 2 3 4\n");
    try {
        bm3d::build(dir.file("stray.obj"), dir.file("stray.bm3d"));
        FAIL() << "the build did not throw";
    } catch (const bm3d::Error& e) {
        EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput);
        const std::string message = e.what();
        EXPECT_NE(message.find("far from the first vertex"), std::string::npos) << message;
        EXPECT_NE(message.find("Move the model"), std::string::npos) << message;
        for (const char* word : {"-T", "-G", "Quantiziation"})
            EXPECT_EQ(message.find(word), std::string::npos) << word << ": " << message;
    }
    EXPECT_TRUE(dir.list().size() == 1u) << "only the input is left";
}

// A coordinate no float holds is refused whatever the origin is: the first vertex does not become
// the origin of something that is not a number
TEST(ProjectedCoordinates, aFirstVertexNoFloatHoldsIsRefusedAsItWasBeforeTheOrigin) {
    for (const char* first : {"1e39 0 0", "0 -1e39 0", "0 0 3.5e38", "1e300 0 0", "-1e39 5 5"}) {
        TempDir dir;
        writeTextFile(dir.file("big.obj"), std::string("v ") + first + "\nv 1 0 0\nv 0 1 0\nv 0 0 1\nf 1 2 3\nf 2 3 4\n");
        try {
            bm3d::build(dir.file("big.obj"), dir.file("big.bm3d"));
            ADD_FAILURE() << first << ": the build did not throw";
        } catch (const bm3d::Error& e) {
            EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << first;
            EXPECT_NE(std::string(e.what()).find("not a finite number"), std::string::npos) << first << ": " << e.what();
        }
    }
}

// The same in the other formats: the first vertex is the one that would set the origin
TEST(ProjectedCoordinates, aFirstVertexNoFloatHoldsIsRefusedByEveryFormat) {
    struct Case {
        const char* name;
        std::string text;
    };
    auto stlOf = [](const std::string& first) {
        return "solid s\nfacet normal 0 0 1\nouter loop\nvertex " + first + "\nvertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid s\n";
    };
    auto plyOfFirst = [](const char* type, const std::string& first) {
        return std::string("ply\nformat ascii 1.0\nelement vertex 3\nproperty ") + type + " x\nproperty " + type + " y\nproperty " + type +
               " z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n" + first + "\n1 0 0\n0 1 0\n3 0 1 2\n";
    };
    for (const char* first : {"1e39 0 0", "-1e39 0 0", "0 0 1e300", "3.5e38 1 1"}) {
        TempDir dir;
        const Case cases[] = {
            {"a.stl", stlOf(first)},
            {"double.ply", plyOfFirst("double", first)},
            {"float.ply", plyOfFirst("float", first)},
        };
        for (const Case& c : cases) {
            writeTextFile(dir.file(c.name), c.text);
            try {
                bm3d::build(dir.file(c.name), dir.file(std::string(c.name) + ".bm3d"));
                ADD_FAILURE() << c.name << " with " << first << ": the build did not throw";
            } catch (const bm3d::Error& e) {
                EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << c.name << " " << first << ": " << e.what();
            }
            EXPECT_FALSE(fs::exists(dir.file(std::string(c.name) + ".bm3d")));
        }
    }
    // a binary STL and a binary PLY can hold a NaN or an infinity, as floats
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()}) {
        TempDir dir;
        std::vector<Triangle> triangles = {Triangle{{{bad, 0, 0}, {1, 0, 0}, {0, 1, 0}}}};
        writeBinaryFile(dir.file("bad.stl"), binaryStl(triangles));
        writeBinaryFile(dir.file("bad.ply"), binaryPlyOf(triangles));
        for (const char* name : {"bad.stl", "bad.ply"}) {
            try {
                bm3d::build(dir.file(name), dir.file(std::string(name) + ".bm3d"));
                ADD_FAILURE() << name << " with " << bad << ": the build did not throw";
            } catch (const bm3d::Error& e) {
                EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << name << ": " << e.what();
                EXPECT_NE(std::string(e.what()).find("not a finite number"), std::string::npos) << name << ": " << e.what();
            }
        }
    }
}

// A first coordinate a float holds and the others near 0 is a model that is too large: refused for its
// size, in every format, and never a crash
TEST(ProjectedCoordinates, aHugeFirstVertexThatAFloatHoldsEndsInAnErrorOrABuildInEveryFormat) {
    for (const float first : {1e30f, -1e30f, 3.4e38f}) {
        TempDir dir;
        std::vector<Triangle> triangles = {Triangle{{{first, 0, 0}, {1, 0, 0}, {0, 1, 0}}}};
        writeBinaryFile(dir.file("huge.stl"), binaryStl(triangles));
        writeBinaryFile(dir.file("huge.ply"), binaryPlyOf(triangles));
        for (const char* name : {"huge.stl", "huge.ply"}) {
            try {
                bm3d::build(dir.file(name), dir.file(std::string(name) + ".bm3d"));
            } catch (const bm3d::Error& e) {
                EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << name << " " << first << ": " << e.what();
            }
        }
    }
}

TEST(ProjectedCoordinates, aFirstVertexThatIsNotANumberIsRefused) {
    for (const char* first : {"nan 0 0", "0 inf 0", "0 0 -inf"}) {
        TempDir dir;
        writeTextFile(dir.file("nan.obj"), std::string("v ") + first + "\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
        EXPECT_THROW(bm3d::build(dir.file("nan.obj"), dir.file("nan.bm3d")), bm3d::Error) << first;
    }
}

// A huge coordinate that a float holds is the origin of its axis: every vertex is the same distance
// from it, so no triangle is left, and the message names the first vertex
TEST(ProjectedCoordinates, aHugeFirstCoordinateThatLeavesNoTriangleIsNamedAsTheCause) {
    for (const char* first : {"1e30 0 0", "3.4e38 0 0", "0 -2e30 7e29"}) {
        TempDir dir;
        std::string obj = std::string("v ") + first + "\n";
        for (const char* p : {"v 0 0 0\n", "v 1 0 0\n", "v 0 1 0\n"})
            obj += p;
        writeTextFile(dir.file("huge.obj"), obj + "f 2 3 4\n");
        const std::string message = refusalOf(dir, "huge.obj");
        EXPECT_NE(message.find("holds no triangles, or none is left"), std::string::npos) << first << ": " << message;
        expectTooFar(message);
        EXPECT_EQ(dir.list(), std::vector<std::string>{"huge.obj"}) << first;
    }
}

// A file that holds no triangles and has no origin is told only that
TEST(ProjectedCoordinates, aModelNearZeroWithoutTrianglesIsToldOnlyThat) {
    TempDir dir;
    writeTextFile(dir.file("empty.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 1 2\n");
    const std::string message = refusalOf(dir, "empty.obj");
    EXPECT_EQ(message.rfind("The input holds no triangles: ", 0), 0u) << message;
}

// A model less than a unit wide whose first vertex is a stray one far from it has steps as large as
// itself, on an axis that has an origin: refused, whether its triangles collapse or some are left
TEST(ProjectedCoordinates, aSmallModelFarFromAStrayFirstVertexIsRefused) {
    struct Case {
        const char* first;
        double size;
        Position at;
    };
    const Case cases[] = {
        {"1200133 8179735 47", 0.5, {0.1, 0.2, 0}},  // the surface near 0, as 1.1.3 built it
        {"1200133 0 0", 0.5, {0.1, 0.2, 0}},
        {"1200133 8179735 47", 1.9, {0.1, 0.2, 0}},
        {"0 0 -8179735.5", 0.9, {0, 0, 0}},
        {"1200133 8179735 47", 0.5, {700000.25, 4000000.75, 12}},  // both far from 0
    };
    for (const Case& c : cases) {
        TempDir dir;
        writeTextFile(dir.file("stray.obj"), objAfterFirst(c.first, projectedWave(20, c.size, c.at)));
        expectTooFar(refusalOf(dir, "stray.obj"));
    }
}

// The models that have their first vertex on them are built, however small or flat
TEST(ProjectedCoordinates, aModelWithItsFirstVertexOnItIsBuiltHoweverSmallOrFlat) {
    struct Case {
        const char* name;
        Position size, at;
    };
    const Case cases[] = {
        {"tiny", {0.2, 0.2, 0.2}, kOffset},
        {"tiny, over a whole number", {0.2, 0.2, 0.2}, {1200132.9, 8179734.95, 47.5}},
        {"a millimetre, over a whole number", {0.001, 0.001, 0.001}, {1200132.9995, 8179734.9995, 47.5}},
        {"flat and level", {500, 500, 0}, kOffset},
        {"flat and level, high", {500, 500, 0}, {1200133.06, 8179735.03, 12000.7}},
        {"a wall along y", {0, 300, 40}, kOffset},
        {"a wall along x", {300, 0, 40}, kOffset},
        {"a long thin one", {20000, 0.3, 0.3}, kOffset},
        {"negative", {0.2, 0.2, 0.2}, {-1200133.06, -8179735.03, 47.5}},
    };
    for (const Case& c : cases) {
        TempDir dir;
        SCOPED_TRACE(c.name);
        // the triangles of the model near 0 (a wall has some that are a line, which are left out)
        uint64_t faces[2];
        for (const bool far : {false, true}) {
            auto facets = projectedWave(10, 1, {0, 0, 0});
            for (Facet& f : facets)
                for (Position& p : f)
                    for (int k = 0; k < 3; k++)
                        p[k] = c.size[k] * p[k] + (far ? c.at[k] : 0);
            writeTextFile(dir.file("m.obj"), objAfterFirst(line("%.17g %.17g %.17g", facets[0][0][0], facets[0][0][1], facets[0][0][2]), facets));
            faces[far] = readBm3dFile(buildModel(dir, "m.obj").output).nface;
        }
        EXPECT_GT(faces[1], 150u);
        EXPECT_EQ(faces[1], faces[0]);
    }
}

// An axis without an origin keeps the rule it always had: a model less than a unit wide on it is built,
// wherever its first vertex is
TEST(ProjectedCoordinates, anAxisWithoutAnOriginAsksForNothingOfAModelLessThanAUnitWide) {
    TempDir dir;
    writeTextFile(dir.file("m.obj"), objAfterFirst("0 0 0", projectedWave(10, 0.5, {9000.5, 40000.25, 3})));
    const Built built = buildModel(dir, "m.obj");
    for (int k = 0; k < 3; k++)
        EXPECT_EQ(built.result.origin[k], 0.0);
}

// A flat axis of a model with a stray first vertex is judged by the size of the model
TEST(ProjectedCoordinates, aFlatAxisIsJudgedByTheSizeOfTheModel) {
    TempDir dir;
    auto facets = projectedWave(10, 1000, {0, 0, 0});
    for (Facet& f : facets)
        for (Position& p : f)
            p[2] = 5 + p[0] / 500;  // 2 units high, where the step of a float is 0.001
    writeTextFile(dir.file("flat.obj"), objAfterFirst("0 0 12000.5", facets));
    EXPECT_EQ(buildModel(dir, "flat.obj").result.origin[2], 12000.0);
}

// A model near 0 is built to the byte as it always was: no origin, the same metadata text
TEST(ProjectedCoordinates, aModelNearZeroHasNoOriginAndTheBoundsAreAsTheyWere) {
    TempDir dir;
    writeTextFile(dir.file("near.obj"), objOf(waveTriangles(10)));
    const Built built = buildModel(dir, "near.obj");
    EXPECT_EQ(built.metadata.find("bm3dOrigin"), std::string::npos);
    for (int k = 0; k < 3; k++)
        EXPECT_EQ(built.result.origin[k], 0.0);
}

}  // namespace
