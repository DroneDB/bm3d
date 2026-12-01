// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// BuildOptions::progress through the library: the reports of a build of each kind of model, in the
// order of the phases, from the work the build does and not from a clock, and what a build that
// fails or a function that throws leaves.

#include <algorithm>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d/bm3d.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

struct Seen {
    std::vector<bm3d::BuildProgress> reports;
    std::vector<std::thread::id> threads;
    // the names of the phases, each once as they come
    std::vector<std::string> phases() const {
        std::vector<std::string> names;
        for (const auto& report : reports)
            if (names.empty() || names.back() != report.phase)
                names.push_back(report.phase);
        return names;
    }
    size_t count(const std::string& phase) const {
        return size_t(std::count_if(reports.begin(), reports.end(), [&](const auto& r) { return phase == r.phase; }));
    }
};

bm3d::BuildOptions options(Seen& seen) {
    bm3d::BuildOptions o;
    o.progress = [&seen](const bm3d::BuildProgress& report) {
        seen.reports.push_back(report);
        seen.threads.push_back(std::this_thread::get_id());
    };
    return o;
}

void expectWellFormed(const Seen& seen) {
    ASSERT_FALSE(seen.reports.empty());
    EXPECT_STREQ(seen.reports.front().phase, "reading-mesh");
    EXPECT_EQ(seen.reports.front().fraction, 0.0);
    EXPECT_STREQ(seen.reports.back().phase, "saving");
    EXPECT_EQ(seen.reports.back().fraction, 1.0);
    for (size_t i = 0; i < seen.reports.size(); i++) {
        EXPECT_GE(seen.reports[i].fraction, 0.0);
        EXPECT_LE(seen.reports[i].fraction, 1.0);
        if (i > 0) {
            EXPECT_GE(seen.reports[i].fraction, seen.reports[i - 1].fraction) << i;
        }
        if (i + 1 < seen.reports.size()) {
            EXPECT_LT(seen.reports[i].fraction, 1.0) << "only the last report of a build that succeeded is 1: " << i;
        }
        EXPECT_EQ(seen.threads[i], std::this_thread::get_id()) << "reports come on the thread of build()";
    }
}

TEST(BuildProgress, aModelWithoutTexturesReportsThreePhasesAndEndsAtOne) {
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(100)));
    Seen seen;
    bm3d::build(dir.file("wave.obj"), dir.file("wave.bm3d"), options(seen));
    expectWellFormed(seen);
    EXPECT_EQ(seen.phases(), (std::vector<std::string>{"reading-mesh", "building-levels", "saving"}));
}

TEST(BuildProgress, aTexturedModelReportsTheReadingOfItsTextures) {
    TempDir dir;
    writeTexturedModel(dir.path(), "t.png");
    writePng(dir.file("t.png"), gradientRaster(3));
    Seen seen;
    bm3d::build(dir.file("model.obj"), dir.file("model.bm3d"), options(seen));
    expectWellFormed(seen);
    EXPECT_EQ(seen.phases(), (std::vector<std::string>{"reading-mesh", "reading-textures", "building-levels", "saving"}));
}

// The textures are read twice (once for the stretch of their samples and once for the pyramid), and each
// reading counts the bytes of its file: the phase ends where the next one starts, the textures being of
// different sizes and decoded on several threads
TEST(BuildProgress, theReadingOfSeveralTexturesOfDifferentSizesEndsWhereTheLevelsStart) {
    TempDir dir;
    std::vector<std::string> names;
    for (int i = 0; i < 6; i++) {
        names.push_back("t" + std::to_string(i) + ".png");
        const int side = 16 + i * 60;
        writePng(dir.file(names.back()), makeRaster(side, side, 3, [](int band, int x, int y) {
                     return double((x * 7 + y * 13 + band * 50 + (x * y) / 11) % 256);
                 }));
    }
    writeSeveralTexturesModel(dir.path(), names);
    for (int threads : {1, 8}) {
        Seen seen;
        bm3d::BuildOptions o = options(seen);
        o.threads = threads;
        bm3d::build(dir.file("several.obj"), dir.file("several.bm3d"), o);
        expectWellFormed(seen);
        double largestOfTextures = 0, startOfLevels = 1;
        for (const auto& report : seen.reports) {
            if (std::string(report.phase) == "reading-textures")
                largestOfTextures = std::max(largestOfTextures, report.fraction);
            if (std::string(report.phase) == "building-levels")
                startOfLevels = std::min(startOfLevels, report.fraction);
        }
        EXPECT_GE(seen.count("reading-textures"), 4u) << threads << " threads";
        // all the work of the phase is told: its last report is at the place where the next phase begins
        EXPECT_NEAR(largestOfTextures, startOfLevels, 0.011) << threads << " threads";
    }
}

// Every format counts the bytes (or the elements) it reads, so that a long file reports as it is read
TEST(BuildProgress, theReadingOfEachFormatReportsBeforeItIsDone) {
    TempDir dir;
    const auto triangles = waveTriangles(100);
    writeTextFile(dir.file("a.obj"), objOf(triangles));
    writeTextFile(dir.file("a.ply"), plyOf(triangles));
    writeBinaryFile(dir.file("b.ply"), binaryPlyOf(triangles));
    writeTextFile(dir.file("a.stl"), asciiStl(triangles));
    writeBinaryFile(dir.file("b.stl"), binaryStl(triangles));
    for (const char* name : {"a.obj", "a.ply", "b.ply", "a.stl", "b.stl"}) {
        Seen seen;
        bm3d::build(dir.file(name), dir.file(std::string(name) + ".bm3d"), options(seen));
        expectWellFormed(seen);
        // the first report is the start of the phase: the others are the file being read (a binary STL
        // is read a million triangles at a time, so this one reports once, at the end)
        EXPECT_GE(seen.count("reading-mesh"), std::string(name) == "b.stl" ? 2u : 4u) << name;
        EXPECT_GE(seen.count("building-levels"), 4u) << name;
        EXPECT_GE(seen.count("saving"), 2u) << name;
        // inside the phase, so before the one of the next phase
        double largestOfMesh = 0, startOfLevels = 1;
        for (const auto& report : seen.reports) {
            if (std::string(report.phase) == "reading-mesh")
                largestOfMesh = std::max(largestOfMesh, report.fraction);
            if (std::string(report.phase) == "building-levels")
                startOfLevels = std::min(startOfLevels, report.fraction);
        }
        EXPECT_LE(largestOfMesh, startOfLevels) << name;
    }
}

// Nothing in the reports comes from a clock: the same input gives the same reports
TEST(BuildProgress, theSameInputGivesTheSameReportsWhateverTheThreads) {
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(100)));
    std::vector<Seen> runs(3);
    int threads[] = {1, 2, 4};
    for (size_t i = 0; i < runs.size(); i++) {
        bm3d::BuildOptions o = options(runs[i]);
        o.threads = threads[i];
        bm3d::build(dir.file("wave.obj"), dir.file("wave" + std::to_string(i) + ".bm3d"), o);
    }
    for (size_t i = 1; i < runs.size(); i++) {
        ASSERT_EQ(runs[i].reports.size(), runs[0].reports.size());
        for (size_t k = 0; k < runs[0].reports.size(); k++) {
            EXPECT_STREQ(runs[i].reports[k].phase, runs[0].reports[k].phase) << k;
            EXPECT_EQ(runs[i].reports[k].fraction, runs[0].reports[k].fraction) << k;
        }
    }
}

// A model of several levels reports as its levels are made
TEST(BuildProgress, aModelOfSeveralLevelsGrowsOverTheLevels) {
    TempDir dir;
    writeBinaryFile(dir.file("large.stl"), binaryStl(waveTriangles(200)));  // 80000 triangles: three levels
    Seen seen;
    bm3d::build(dir.file("large.stl"), dir.file("large.bm3d"), options(seen));
    expectWellFormed(seen);
    EXPECT_GE(seen.count("building-levels"), 10u);
}

TEST(BuildProgress, aBuildThatFailsReportsNoOneAndLeavesNothing) {
    TempDir dir;
    // a binary STL cut in the middle of a triangle: read for a while, then refused
    std::string stl = binaryStl(waveTriangles(100));
    stl.resize(stl.size() - 25);
    writeBinaryFile(dir.file("cut.stl"), stl);
    writeTextFile(dir.file("text.obj"), "not a model\n");
    for (const char* name : {"cut.stl", "text.obj"}) {
        Seen seen;
        EXPECT_THROW(bm3d::build(dir.file(name), dir.file("out.bm3d"), options(seen)), bm3d::Error) << name;
        for (const auto& report : seen.reports)
            EXPECT_LT(report.fraction, 1.0) << name;
    }
    EXPECT_FALSE(fs::exists(dir.file("out.bm3d")));
}

// A build that is refused before it starts reports nothing
TEST(BuildProgress, anArgumentThatIsRefusedReportsNothing) {
    TempDir dir;
    Seen seen;
    bm3d::BuildOptions o = options(seen);
    o.threads = -1;
    EXPECT_THROW(bm3d::build(dir.file("missing.obj"), dir.file("out.bm3d"), o), bm3d::Error);
    EXPECT_TRUE(seen.reports.empty());
}

// The function that throws stops the build as one of the logger does: with an error of the library
// that carries what was thrown. Nothing is left, and an earlier file is as it was, whatever the report
// that throws, but the last: the file has its name then, is complete, and stays
TEST(BuildProgress, aFunctionThatThrowsStopsTheBuildAndLeavesNoOutputUnlessItIsAlreadyMade) {
    TempDir dir;
    writeBinaryFile(dir.file("large.stl"), binaryStl(waveTriangles(100)));
    Seen all;
    bm3d::build(dir.file("large.stl"), dir.file("ref.bm3d"), options(all));
    ASSERT_GE(all.reports.size(), 6u);
    const std::string complete = readBinaryFile(dir.file("ref.bm3d"));
    ASSERT_FALSE(complete.empty());
    std::filesystem::remove(dir.file("ref.bm3d"));

    // the first report, one in each phase, the last before the one that says it is done, and that one
    const size_t last = all.reports.size() - 1;
    std::vector<size_t> where = {0, last - 1, last};
    for (const char* phase : {"reading-mesh", "building-levels", "saving"})
        for (size_t i = 1; i < all.reports.size(); i++)
            if (std::string(all.reports[i].phase) == phase) {
                where.push_back(i);
                break;
            }
    const std::string earlier = "an earlier file";
    for (const bool hasEarlier : {false, true}) {
        for (const size_t stopAt : where) {
            const std::string what = "report " + std::to_string(stopAt) + (hasEarlier ? " with" : " without") + " an earlier file";
            std::filesystem::remove(dir.file("out.bm3d"));
            if (hasEarlier)
                writeBinaryFile(dir.file("out.bm3d"), earlier);
            size_t seen = 0;
            bm3d::BuildOptions o;
            o.progress = [&](const bm3d::BuildProgress&) {
                if (seen++ == stopAt)
                    throw std::runtime_error("the caller has had enough");
            };
            try {
                bm3d::build(dir.file("large.stl"), dir.file("out.bm3d"), o);
                ADD_FAILURE() << "the build did not stop at " << what;
            } catch (const bm3d::Error& e) {
                EXPECT_NE(std::string(e.what()).find("the caller has had enough"), std::string::npos) << e.what();
            }
            const std::string expected = stopAt == last ? complete : hasEarlier ? earlier : std::string();
            EXPECT_TRUE(readBinaryFile(dir.file("out.bm3d")) == expected) << what;
            EXPECT_EQ(fs::exists(dir.file("out.bm3d")), !expected.empty()) << what;
            // and no scratch file
            EXPECT_EQ(dir.list().size(), expected.empty() ? 1u : 2u) << what;
        }
    }
}

// A function that is empty is no cost and no change of the file
TEST(BuildProgress, theFileIsTheSameWithAndWithoutTheFunction) {
    TempDir dir;
    writeBinaryFile(dir.file("wave.stl"), binaryStl(waveTriangles(50)));
    Seen seen;
    bm3d::build(dir.file("wave.stl"), dir.file("with.bm3d"), options(seen));
    bm3d::build(dir.file("wave.stl"), dir.file("without.bm3d"));
    EXPECT_EQ(readBinaryFile(dir.file("with.bm3d")).size(), readBinaryFile(dir.file("without.bm3d")).size());
    EXPECT_EQ(readBinaryFile(dir.file("with.bm3d")), readBinaryFile(dir.file("without.bm3d")));
}

}  // namespace
