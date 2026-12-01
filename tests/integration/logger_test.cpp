// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The warnings of a build go to the logger of the BuildOptions and nowhere else: the library writes
// nothing to the standard streams.

#include <regex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d/bm3d.h"
#include "env_var_guard.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

// A binary STL with bytes after its last triangle, which are ignored with a warning
void writePaddedStl(const TempDir& dir) {
    writeBinaryFile(dir.file("padded.stl"), binaryStl(waveTriangles(20)) + std::string(7, 'x'));
}

TEST(BuildLogger, aWarningOfALoaderIsGivenToTheLogger) {
    TempDir dir;
    writePaddedStl(dir);
    std::vector<std::string> warnings;
    bm3d::BuildOptions options;
    options.logger = [&](const std::string& message) { warnings.push_back(message); };
    bm3d::build(dir.file("padded.stl"), dir.file("padded.bm3d"), options);
    ASSERT_EQ(warnings.size(), 1u);
    // the text only: the prefix and the line end are the business of whoever prints it
    EXPECT_EQ(warnings[0].find("stl file "), 0u);
    EXPECT_NE(warnings[0].find(" holds 7 bytes after its 800 triangles; they are ignored"), std::string::npos);
}

TEST(BuildLogger, aBuildWithoutALoggerWritesNothingToTheStandardStreams) {
    TempDir dir;
    writePaddedStl(dir);
    testing::internal::CaptureStderr();
    testing::internal::CaptureStdout();
    bm3d::build(dir.file("padded.stl"), dir.file("padded.bm3d"));
    EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
}

TEST(BuildLogger, aBuildWithNoWarningNeverCallsTheLogger) {
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(20)));
    int calls = 0;
    bm3d::BuildOptions options;
    options.logger = [&](const std::string&) { ++calls; };
    bm3d::build(dir.file("wave.obj"), dir.file("wave.bm3d"), options);
    EXPECT_EQ(calls, 0);
}

// The lines of BM3D_PROFILE: a line for each phase of the build, in the order of the build
std::vector<std::string> profileLines(const std::vector<std::string>& messages) {
    std::vector<std::string> lines;
    for (const std::string& message : messages)
        if (message.rfind("profile ", 0) == 0)
            lines.push_back(message);
    return lines;
}

std::vector<std::string> phasesOf(const std::vector<std::string>& lines) {
    static const std::regex format("^profile ([a-z-]+): [0-9]+\\.[0-9]{3} s( of thread time)?$");
    std::vector<std::string> phases;
    for (const std::string& line : lines) {
        std::smatch match;
        EXPECT_TRUE(std::regex_match(line, match, format)) << line;
        if (match.size() > 1)
            phases.push_back(match[1]);
    }
    return phases;
}

std::vector<std::string> buildWithProfile(const TempDir& dir, const std::string& input, int threads) {
    std::vector<std::string> messages;
    bm3d::BuildOptions options;
    options.threads = threads;
    options.logger = [&](const std::string& message) { messages.push_back(message); };
    bm3d::build(dir.file(input), dir.file("out.bm3d"), options);
    return messages;
}

TEST(BuildProfile, withTheVariableAtOneEachPhaseIsGivenToTheLoggerWithItsTime) {
    EnvVarGuard profile("BM3D_PROFILE", "1");
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(20)));
    for (int threads : {1, 4}) {
        const std::vector<std::string> phases = phasesOf(profileLines(buildWithProfile(dir, "wave.obj", threads)));
        // a model with no texture reads none, and has none of the stages of a texture
        EXPECT_EQ(phases, (std::vector<std::string>{"reading-mesh", "kd-tree", "building-levels", "saving", "node-prepare",
                                                    "node-geometry", "node-commit"}))
            << threads << " threads";
    }
}

TEST(BuildProfile, aModelWithTexturesHasTheStagesOfATextureToo) {
    EnvVarGuard profile("BM3D_PROFILE", "1");
    TempDir dir;
    writeBmp(dir.file("texture.bmp"), makeRaster(64, 64, 3, [](int band, int x, int y) { return double((x + y + band) % 256); }));
    writeGridModel(dir.path(), 20, "texture.bmp");
    const std::vector<std::string> phases = phasesOf(profileLines(buildWithProfile(dir, "grid.obj", 2)));
    EXPECT_EQ(phases, (std::vector<std::string>{"reading-mesh", "reading-textures", "kd-tree", "building-levels", "saving",
                                                "node-prepare", "texture-plan", "tile-reads", "texture-compose",
                                                "node-geometry", "texture-encode", "node-commit"}));
}

TEST(BuildProfile, theLinesTellWhichTimesAreWallTimeAndWhichAreTheTimeOfTheThreads) {
    EnvVarGuard profile("BM3D_PROFILE", "1");
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(20)));
    for (const std::string& line : profileLines(buildWithProfile(dir, "wave.obj", 2))) {
        const bool stageOfANode = line.rfind("profile node-", 0) == 0;
        EXPECT_EQ(line.find("of thread time") != std::string::npos, stageOfANode) << line;
    }
}

TEST(BuildProfile, withAnotherValueOrNoVariableTheLoggerGetsNoLine) {
    TempDir dir;
    writeTextFile(dir.file("wave.obj"), objOf(waveTriangles(20)));
    for (const char* value : {"0", "yes", "", "true", "11"}) {
        EnvVarGuard profile("BM3D_PROFILE", value);
        EXPECT_TRUE(buildWithProfile(dir, "wave.obj", 2).empty()) << "BM3D_PROFILE=" << value;
    }
    EnvVarGuard unset("BM3D_PROFILE");
    EXPECT_TRUE(buildWithProfile(dir, "wave.obj", 2).empty()) << "BM3D_PROFILE not set";
}

TEST(BuildProfile, theProfileIsTheLastWordOfABuildThatWarns) {
    EnvVarGuard profile("BM3D_PROFILE", "1");
    TempDir dir;
    writePaddedStl(dir);
    const std::vector<std::string> messages = buildWithProfile(dir, "padded.stl", 1);
    ASSERT_FALSE(messages.empty());
    EXPECT_EQ(messages.front().find("stl file "), 0u) << "the warnings of the build come first";
    EXPECT_EQ(messages.back().rfind("profile ", 0), 0u);
}

}  // namespace
