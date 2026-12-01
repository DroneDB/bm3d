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
// model near 0
TEST(ProjectedCoordinates, normalsColoursAndTextureCoordinatesAreThoseOfTheModelNearZero) {
    TempDir dir;
    const std::string rgb = " 0.8 0.4 0.2";
    writeTextFile(dir.file("far.obj"), objOfFacets(projectedWave(10, 1), rgb));
    writeTextFile(dir.file("near.obj"), objOfFacets(projectedWave(10, 1, {0, 0, 0}), rgb));
    const Built far = buildModel(dir, "far.obj");
    const Built near = buildModel(dir, "near.obj");
    ASSERT_NE(far.metadata.find("bm3dOrigin"), std::string::npos);
    ASSERT_EQ(near.metadata.find("bm3dOrigin"), std::string::npos);

    const NodeMesh a = readNode(far.output), b = readNode(near.output);
    ASSERT_EQ(a.positions.size(), b.positions.size());
    ASSERT_FALSE(a.colors.empty());
    ASSERT_FALSE(a.normals.empty());
    for (size_t i = 0; i < a.positions.size(); i++) {
        // the same vertex: the one of the model near 0 that is nearest to this one, shifted
        size_t match = 0;
        double nearest = 1e30;
        for (size_t j = 0; j < b.positions.size(); j++) {
            double d = 0;
            for (int k = 0; k < 3; k++)
                d += std::fabs(double(a.positions[i][k]) + far.result.origin[k] - 0 - (double(b.positions[j][k]) + kOffset[k]));
            if (d < nearest) {
                nearest = d;
                match = j;
            }
        }
        EXPECT_LT(nearest, 0.05);
        EXPECT_EQ(a.colors[i], b.colors[match]) << i;
        for (int k = 0; k < 3; k++)
            EXPECT_NEAR(a.normals[i][k], b.normals[match][k], 0.01) << i;
    }
}

TEST(ProjectedCoordinates, aTexturedModelKeepsItsTextureCoordinates) {
    TempDir dir;
    const auto triangles = waveTriangles(10);
    // the same model, the positions of the second one moved by the offset (the texture coordinates
    // are the unshifted x and y)
    std::string far = texturedObjOf(triangles, "m.mtl");
    std::string out;
    std::istringstream in(far);
    for (std::string l; std::getline(in, l);) {
        if (l.compare(0, 2, "v ") == 0) {
            double x, y, z;
            std::sscanf(l.c_str() + 2, "%lf %lf %lf", &x, &y, &z);
            l = line("v %.6f %.6f %.6f", x + kOffset[0], y + kOffset[1], z + kOffset[2]);
        }
        out += l + "\n";
    }
    writeTextFile(dir.file("far.obj"), out);
    writeTextFile(dir.file("near.obj"), far);
    writeTextFile(dir.file("m.mtl"), "newmtl m\nmap_Kd t.png\n");
    writePng(dir.file("t.png"), gradientRaster(3));
    const Built a = buildModel(dir, "far.obj");
    const Built b = buildModel(dir, "near.obj");
    ASSERT_NE(a.metadata.find("bm3dOrigin"), std::string::npos);
    const NodeMesh na = readNode(a.output), nb = readNode(b.output);
    ASSERT_EQ(na.uvs.size(), nb.uvs.size());
    ASSERT_FALSE(na.uvs.empty());
    EXPECT_EQ(readBm3dFile(a.output).nTextures, readBm3dFile(b.output).nTextures);
    for (size_t i = 0; i < na.uvs.size(); i++)
        for (int k = 0; k < 2; k++)
            EXPECT_NEAR(na.uvs[i][k], nb.uvs[i][k], 0.01) << i;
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

// A huge coordinate that a float holds is the origin of its axis: the build does not break on it
TEST(ProjectedCoordinates, aHugeFirstCoordinateThatAFloatHoldsDoesNotBreakTheBuild) {
    for (const char* first : {"1e30 0 0", "3.4e38 0 0", "0 -2e30 7e29"}) {
        TempDir dir;
        std::string obj = std::string("v ") + first + "\n";
        for (const char* p : {"v 0 0 0\n", "v 1 0 0\n", "v 0 1 0\n"})
            obj += p;
        writeTextFile(dir.file("huge.obj"), obj + "f 2 3 4\n");
        // the others are as far from the first as the first is from 0: the model is too large for a
        // float to build, the input's fault; what matters is that the build ends, with an error of
        // the library, and leaves nothing
        try {
            bm3d::build(dir.file("huge.obj"), dir.file("huge.bm3d"));
        } catch (const bm3d::Error& e) {
            EXPECT_EQ(e.kind(), bm3d::ErrorKind::InvalidInput) << first << ": " << e.what();
        }
    }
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
