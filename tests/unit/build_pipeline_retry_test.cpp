// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The retries of a build through the pipeline: what a try that fails in a way the input can be built
// round leads to, the warnings it gives the logger and the error of the API that a failure ends in.
// No small input fails in these ways (a node needs a texture over 16K a side, or more vertices than
// a node holds), so the tries are made by functions that throw; the last test builds a model whose
// faces of many colours give a node more vertices than it holds, with nodes larger than the default.

#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d_file.h"
#include "model_files.h"
#include "temp_dir.h"

#include "api/error_mapping.h"
#include "bm3d/bm3d.h"
#include "build/build_pipeline.h"
#include "common/error.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

// What a run of the pipeline with the given tries left behind
struct Outcome {
    std::vector<Attempt> attempts;
    std::vector<std::string> warnings;
    bool succeeded = false;
    bool apiErrorRaised = false;
    bm3d::ErrorKind kind = bm3d::ErrorKind::BuildFailed;
    std::string message;
};

// Runs the pipeline with tries that call `tryOf` with the number of the try (from 0) and the attempt
Outcome outcomeOf(const std::function<void(size_t, const Attempt&)>& tryOf, int nodeFaces = 16384) {
    Outcome result;
    BuildSettings settings;
    settings.nodeFaces = nodeFaces;
    const BuildPipeline pipeline(
        settings, [&](const std::string& message) { result.warnings.push_back(message); },
        MeshLoaderRegistry::standard(), [&](const Attempt& attempt, BuildPipeline::Run&) {
            result.attempts.push_back(attempt);
            tryOf(result.attempts.size() - 1, attempt);
        });
    try {
        try {
            pipeline.build("in.obj", "out.bm3d", 3, {});
            result.succeeded = true;
        } catch (...) {
            rethrowAsApiError();
        }
    } catch (const bm3d::Error& e) {
        result.apiErrorRaised = true;
        result.kind = e.kind();
        result.message = e.what();
    }
    return result;
}

TEST(BuildPipelineRetries, aBuildThatNeedsNoRetryGivesNoWarning) {
    const Outcome r = outcomeOf([](size_t, const Attempt&) {});
    EXPECT_TRUE(r.succeeded);
    ASSERT_EQ(r.attempts.size(), 1u);
    EXPECT_TRUE(r.attempts[0].withTextures);
    EXPECT_EQ(r.attempts[0].nodeFaces, 16384);
    EXPECT_EQ(r.attempts[0].threads, 3);
    EXPECT_TRUE(r.warnings.empty());
}

TEST(BuildPipelineRetries, aTextureThatCannotBePackedIsBuiltWithoutTexturesAndTheWarningsSayIt) {
    const Outcome r = outcomeOf([](size_t n, const Attempt&) {
        if (n == 0)
            throw TexturePackingError("Failed packing");
    });
    EXPECT_TRUE(r.succeeded);
    ASSERT_EQ(r.attempts.size(), 2u);
    EXPECT_TRUE(r.attempts[0].withTextures);
    EXPECT_FALSE(r.attempts[1].withTextures);
    EXPECT_EQ(r.attempts[1].nodeFaces, 16384);
    EXPECT_EQ(r.attempts[1].threads, 3);
    // the reason of the retry when it is made, then what the file came out as
    ASSERT_EQ(r.warnings.size(), 2u);
    EXPECT_EQ(r.warnings[0], "Failed packing");
    EXPECT_EQ(r.warnings[1], "textures could not be packed; built without textures");
}

TEST(BuildPipelineRetries, aPackingFailureWithoutTexturesIsTheFailureOfTheBuild) {
    const Outcome r = outcomeOf([](size_t, const Attempt&) { throw TexturePackingError("Failed packing"); });
    EXPECT_FALSE(r.succeeded);
    EXPECT_EQ(r.attempts.size(), 2u);
    ASSERT_TRUE(r.apiErrorRaised);
    EXPECT_EQ(r.kind, bm3d::ErrorKind::BuildFailed);
    EXPECT_EQ(r.message, "Failed packing");
    // only the retry that was made is told; no build came out, so no summary
    ASSERT_EQ(r.warnings.size(), 1u);
    EXPECT_EQ(r.warnings[0], "Failed packing");
}

TEST(BuildPipelineRetries, aNodeThatIsTooLargeIsBuiltAgainWithHalfAsManyTrianglesEachTime) {
    const Outcome r = outcomeOf([](size_t n, const Attempt&) {
        if (n < 2)
            throw NodeTooLargeError("a node has too many vertices");
    });
    EXPECT_TRUE(r.succeeded);
    ASSERT_EQ(r.attempts.size(), 3u);
    EXPECT_EQ(r.attempts[0].nodeFaces, 16384);
    EXPECT_EQ(r.attempts[1].nodeFaces, 8192);
    EXPECT_EQ(r.attempts[2].nodeFaces, 4096);
    for (const Attempt& attempt : r.attempts)
        EXPECT_TRUE(attempt.withTextures);
    ASSERT_EQ(r.warnings.size(), 3u);
    EXPECT_EQ(r.warnings[0], "a node has too many vertices");
    EXPECT_EQ(r.warnings[1], "a node has too many vertices");
    EXPECT_EQ(r.warnings[2],
              "built with nodes of 4096 triangles instead of 16384: once split along their texture seams "
              "and colour borders, larger nodes have more vertices than a node holds");
}

TEST(BuildPipelineRetries, nodesThatAreStillTooLargeAfterTheLastRetryEndTheBuildWithAnErrorThatSaysSo) {
    const Outcome r = outcomeOf([](size_t, const Attempt&) { throw NodeTooLargeError("a node has too many vertices"); });
    EXPECT_FALSE(r.succeeded);
    // the first try and three with smaller nodes
    ASSERT_EQ(r.attempts.size(), 4u);
    EXPECT_EQ(r.attempts[3].nodeFaces, 2048);
    ASSERT_TRUE(r.apiErrorRaised);
    EXPECT_EQ(r.kind, bm3d::ErrorKind::BuildFailed);
    EXPECT_NE(r.message.find("nodes of at most 2048 triangles"), std::string::npos);
    EXPECT_NE(r.message.find("the build started with 16384"), std::string::npos);
    EXPECT_EQ(r.warnings.size(), 3u);
}

TEST(BuildPipelineRetries, bothFallbacksCanFollowEachOtherAndBothAreInTheSummary) {
    const Outcome r = outcomeOf([](size_t n, const Attempt& attempt) {
        if (n == 0)
            throw NodeTooLargeError("too many vertices");
        if (attempt.withTextures)
            throw TexturePackingError("Failed packing");
    });
    EXPECT_TRUE(r.succeeded);
    ASSERT_EQ(r.attempts.size(), 3u);
    EXPECT_EQ(r.attempts[2].nodeFaces, 8192);
    EXPECT_FALSE(r.attempts[2].withTextures);
    ASSERT_EQ(r.warnings.size(), 4u);
    EXPECT_EQ(r.warnings[0], "too many vertices");
    EXPECT_EQ(r.warnings[1], "Failed packing");
    EXPECT_NE(r.warnings[2].find("nodes of 8192 triangles instead of 16384"), std::string::npos);
    EXPECT_EQ(r.warnings[3], "textures could not be packed; built without textures");
}

TEST(BuildPipelineRetries, aFailureThatIsNotTheInputsToBuildRoundIsNotRetried) {
    const Outcome input = outcomeOf([](size_t, const Attempt&) { throw InputError("could not open file x"); });
    EXPECT_EQ(input.attempts.size(), 1u);
    ASSERT_TRUE(input.apiErrorRaised);
    EXPECT_EQ(input.kind, bm3d::ErrorKind::InvalidInput);
    EXPECT_TRUE(input.warnings.empty());

    const Outcome scratch = outcomeOf([](size_t, const Attempt&) { throw ScratchError("disk full"); });
    EXPECT_EQ(scratch.attempts.size(), 1u);
    ASSERT_TRUE(scratch.apiErrorRaised);
    EXPECT_EQ(scratch.kind, bm3d::ErrorKind::BuildFailed);
    EXPECT_TRUE(scratch.warnings.empty());
}

// A node of faces of many colours has more vertices once they are split, up to three for each
// triangle: a node over the vertices a node holds is built again with smaller nodes, as a node of a
// fragmented texture is
TEST(BuildPipelineRetries, aNodeOfFacesOfManyColoursIsBuiltAgainWithSmallerNodes) {
    TempDir dir;
    const auto triangles = waveTriangles(128);  // 32768 triangles
    std::vector<uint16_t> attributes;
    for (size_t i = 0; i < triangles.size(); i++)
        attributes.push_back(uint16_t(0x8000 | (i * 7919 % 0x8000)));  // every face a colour of its own
    writeBinaryFile(dir.file("many.stl"), binaryStl(triangles, std::string("Materialise COLOR=") + char(200) +
                                                                   char(100) + char(50) + char(32),
                                                    attributes));
    BuildSettings settings;
    settings.nodeFaces = 32768;
    std::vector<std::string> warnings;
    const BuildPipeline pipeline(settings, [&](const std::string& message) { warnings.push_back(message); });
    ASSERT_NO_THROW(pipeline.build(pathToUtf8(dir.file("many.stl")), pathToUtf8(dir.file("many.bm3d")), 2, {}));
    ASSERT_FALSE(warnings.empty());
    EXPECT_NE(warnings.back().find("built with nodes of 16384 triangles instead of 32768"), std::string::npos)
        << warnings.back();
    const Bm3dFile h = readBm3dFile(dir.file("many.bm3d"));
    for (uint32_t node = 0; node + 1 < h.nNodes; node++)
        EXPECT_LE(readNode(dir.file("many.bm3d"), node).positions.size(), 60000u) << "node " << node;
}

// What a build tells, in the order it tells it: the warnings and the reports of progress in one list
struct Told {
    std::vector<std::string> events;  // "warning: ..." or "<phase> <fraction>"
    std::vector<bm3d::BuildProgress> reports;
};

// Runs the pipeline with the tries `tryOf` (which may drive the progress of the run) and the output
// file `output`; `onWarning` may throw
Told told(const std::function<void(size_t, const Attempt&, BuildPipeline::Run&)>& tryOf, const std::string& output,
          const std::function<void(const std::string&)>& onWarning = nullptr, bool* succeeded = nullptr) {
    Told result;
    size_t attempts = 0;
    BuildSettings settings;
    const BuildPipeline pipeline(
        settings,
        [&](const std::string& message) {
            result.events.push_back("warning: " + message);
            if (onWarning)
                onWarning(message);
        },
        MeshLoaderRegistry::standard(),
        [&](const Attempt& attempt, BuildPipeline::Run& run) { tryOf(attempts++, attempt, run); });
    const auto progress = [&](const bm3d::BuildProgress& report) {
        result.reports.push_back(report);
        result.events.push_back(std::string(report.phase) + " " + std::to_string(report.fraction));
    };
    try {
        pipeline.build("in.obj", output, 2, {}, progress);
        if (succeeded)
            *succeeded = true;
    } catch (const std::exception&) {
        if (succeeded)
            *succeeded = false;
    }
    return result;
}

// A wave whose triangles have a colour each, which gives a node of 32768 triangles more vertices than it
// holds, and so a retry
void writeManyColoursStl(const fs::path& file, const std::vector<bm3dtest::Triangle>& triangles = waveTriangles(128)) {
    std::vector<uint16_t> attributes;
    for (size_t i = 0; i < triangles.size(); i++)
        attributes.push_back(uint16_t(0x8000 | (i * 7919 % 0x8000)));
    writeBinaryFile(file, binaryStl(triangles, std::string("Materialise COLOR=") + char(200) + char(100) + char(50) + char(32),
                                    attributes));
}

// One phase of work done: told as the stages tell it
void work(BuildPipeline::Run& run, BuildPhase phase, int steps) {
    run.progress.begin(phase);
    run.progress.work()->expect(uint64_t(steps));
    for (int i = 0; i < steps; i++)
        run.progress.work()->advance(1);
}

TEST(BuildPipelineProgress, aBuildThatIsTriedAgainStartsFromTheFirstPhaseAndTheFractionDoesNotGoBack) {
    bool succeeded = false;
    const Told r = told(
        [](size_t n, const Attempt& attempt, BuildPipeline::Run& run) {
            run.progress.meshRead(attempt.withTextures);
            if (attempt.withTextures)
                work(run, BuildPhase::ReadingTextures, 4);
            work(run, BuildPhase::BuildingLevels, 10);
            if (n == 0)
                throw TexturePackingError("Failed packing");
            work(run, BuildPhase::Saving, 3);
        },
        "out.bm3d", nullptr, &succeeded);
    ASSERT_TRUE(succeeded);
    ASSERT_FALSE(r.reports.empty());
    // two tries: the first goes as far as the levels, the second has no textures
    std::vector<std::string> phases;
    for (const auto& report : r.reports)
        if (phases.empty() || phases.back() != report.phase)
            phases.push_back(report.phase);
    EXPECT_EQ(phases, (std::vector<std::string>{"reading-mesh", "reading-textures", "building-levels", "reading-mesh",
                                                "building-levels", "saving"}));
    for (size_t i = 1; i < r.reports.size(); i++)
        EXPECT_GE(r.reports[i].fraction, r.reports[i - 1].fraction) << i;
    EXPECT_EQ(r.reports.back().fraction, 1.0);
    for (size_t i = 0; i + 1 < r.reports.size(); i++)
        EXPECT_LT(r.reports[i].fraction, 1.0) << i;
}

// The report that the build is done is the last thing the build does: after the warnings of the end
TEST(BuildPipelineProgress, theReportOfOneIsAfterTheSummaryWarningsOfARetry) {
    const Told r = told(
        [](size_t n, const Attempt&, BuildPipeline::Run& run) {
            work(run, BuildPhase::Saving, 2);
            if (n == 0)
                throw NodeTooLargeError("a node has too many vertices");
        },
        "out.bm3d");
    ASSERT_GE(r.events.size(), 3u);
    EXPECT_EQ(r.events.back(), "saving 1.000000");
    EXPECT_EQ(r.events[r.events.size() - 2].rfind("warning: built with nodes of", 0), 0u) << r.events[r.events.size() - 2];
}

// A warning of the end that throws, after the file has replaced an earlier one: no report of one, the
// build throws, and the new file stays
TEST(BuildPipelineProgress, aSummaryWarningThatThrowsLeavesTheFinishedFileAndNoReportOfOne) {
    TempDir dir;
    const std::string output = pathToUtf8(dir.file("out.bm3d"));
    writeTextFile(dir.file("out.bm3d"), "an earlier file");
    bool succeeded = true;
    const Told r = told(
        [&](size_t n, const Attempt&, BuildPipeline::Run& run) {
            work(run, BuildPhase::Saving, 2);
            if (n == 0)
                throw NodeTooLargeError("a node has too many vertices");
            writeTextFile(dir.file("out.bm3d"), "the file the build made");
        },
        output,
        [](const std::string& message) {
            if (message.rfind("built with nodes of", 0) == 0)
                throw std::runtime_error("the logger refuses");
        },
        &succeeded);
    EXPECT_FALSE(succeeded);
    for (const auto& report : r.reports)
        EXPECT_LT(report.fraction, 1.0);
    EXPECT_EQ(readBinaryFile(dir.file("out.bm3d")), "the file the build made");
}

// The same of a real build, and of the warning of the retry itself, which comes before there is a file
TEST(BuildPipelineProgress, aLoggerThatThrowsInARealBuildLosesNoFile) {
    TempDir dir;
    writeManyColoursStl(dir.file("many.stl"));
    BuildSettings settings;
    settings.nodeFaces = 32768;
    const std::string input = pathToUtf8(dir.file("many.stl"));
    BuildPipeline(settings, nullptr).build(input, pathToUtf8(dir.file("ref.bm3d")), 2, {});
    const std::string complete = readBinaryFile(dir.file("ref.bm3d"));

    for (const bool atSummary : {false, true}) {
        writeTextFile(dir.file("out.bm3d"), "an earlier file");
        bool thrown = false;
        const BuildPipeline pipeline(settings, [&](const std::string& message) {
            if ((message.find("instead of 32768") != std::string::npos) == atSummary) {
                thrown = true;
                throw std::runtime_error("the logger refuses");
            }
        });
        EXPECT_THROW(pipeline.build(input, pathToUtf8(dir.file("out.bm3d")), 2, {}), std::runtime_error);
        EXPECT_TRUE(thrown);
        EXPECT_TRUE(readBinaryFile(dir.file("out.bm3d")) == (atSummary ? complete : "an earlier file")) << atSummary;
        EXPECT_EQ(dir.list().size(), 3u) << "many.stl, ref.bm3d, out.bm3d";
    }
}

// The function of the caller that throws stops the build, and no file is left
TEST(BuildPipelineProgress, aReportThatThrowsStopsTheBuild) {
    TempDir dir;
    const std::string output = pathToUtf8(dir.file("out.bm3d"));
    size_t tries = 0;
    BuildSettings settings;
    const BuildPipeline pipeline(settings, nullptr, MeshLoaderRegistry::standard(),
                                 [&](const Attempt&, BuildPipeline::Run& run) {
                                     tries++;
                                     work(run, BuildPhase::BuildingLevels, 10);
                                 });
    int calls = 0;
    EXPECT_THROW(pipeline.build("in.obj", output, 1, {}, [&](const bm3d::BuildProgress&) {
        if (++calls == 3)
            throw std::runtime_error("enough");
    }),
                 std::runtime_error);
    EXPECT_EQ(tries, 1u);
    EXPECT_TRUE(dir.list().empty());
}

// A build that is told nothing of its progress counts nothing
TEST(BuildPipelineProgress, withoutAFunctionTheStagesGetNoSinkToTell) {
    BuildSettings settings;
    bool asked = false;
    const BuildPipeline pipeline(settings, nullptr, MeshLoaderRegistry::standard(),
                                 [&](const Attempt&, BuildPipeline::Run& run) { asked = run.progress.work() != nullptr; });
    pipeline.build("in.obj", "out.bm3d", 1, {});
    EXPECT_FALSE(asked);
}

// A real retry: the phases of the first try end where the nodes are found too large, and the second
// starts again from the first phase; the fraction goes on from where it was
TEST(BuildPipelineProgress, aRealBuildThatIsTriedAgainReportsTheFirstPhaseAgainAndEndsAtOne) {
    TempDir dir;
    writeManyColoursStl(dir.file("many.stl"));
    BuildSettings settings;
    settings.nodeFaces = 32768;
    std::vector<bm3d::BuildProgress> reports;
    const BuildPipeline pipeline(settings, nullptr);
    ASSERT_NO_THROW(pipeline.build(pathToUtf8(dir.file("many.stl")), pathToUtf8(dir.file("many.bm3d")), 2, {},
                                   [&](const bm3d::BuildProgress& report) { reports.push_back(report); }));
    int starts = 0;
    for (size_t i = 0; i < reports.size(); i++) {
        if (std::string(reports[i].phase) == "reading-mesh" && (i == 0 || std::string(reports[i - 1].phase) != "reading-mesh"))
            starts++;
        if (i > 0) {
            EXPECT_GE(reports[i].fraction, reports[i - 1].fraction) << i;
        }
        if (i + 1 < reports.size()) {
            EXPECT_LT(reports[i].fraction, 1.0) << i;
        }
    }
    EXPECT_EQ(starts, 2) << "the first try and the one with smaller nodes";
    EXPECT_EQ(reports.back().fraction, 1.0);
    EXPECT_STREQ(reports.back().phase, "saving");
}

// The mesh is read again for each try, and a file of single precision positions far from 0 is the
// same file in each: the warning that says so is one for the build
TEST(BuildPipelineRetries, theWarningOfSinglePrecisionPositionsIsGivenOnceWhateverTheNumberOfTries) {
    TempDir dir;
    // the wave of the test above, 128 units across at a projected position: a float has a step of
    // 0.125 there, so the vertices a unit apart are kept
    auto triangles = waveTriangles(128);
    for (auto& t : triangles)
        for (auto& c : t) {
            c[0] = c[0] * 128 + 1200133.0f;
            c[1] = c[1] * 128 + 8179735.0f;
            c[2] = c[2] * 128 + 47.0f;
        }
    writeManyColoursStl(dir.file("many.stl"), triangles);
    BuildSettings settings;
    settings.nodeFaces = 32768;
    std::vector<std::string> warnings;
    const BuildPipeline pipeline(settings, [&](const std::string& message) { warnings.push_back(message); });
    ASSERT_NO_THROW(pipeline.build(pathToUtf8(dir.file("many.stl")), pathToUtf8(dir.file("many.bm3d")), 2, {}));
    int precision = 0, retried = 0;
    for (const std::string& warning : warnings) {
        precision += warning.find("single precision") != std::string::npos;
        retried += warning.find("instead of 32768") != std::string::npos;
    }
    EXPECT_EQ(precision, 1);
    EXPECT_EQ(retried, 1) << "the build was not tried again: the test does not test what it says";
}

}  // namespace
