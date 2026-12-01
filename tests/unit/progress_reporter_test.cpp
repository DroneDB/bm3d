// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the reports of a build look like, from the work its stages tell (src/build/progress_reporter.h):
// the phases in order, a fraction that only grows, and 1 for a build that is done and for no other.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "build/hierarchy_builder.h"
#include "build/progress_reporter.h"
#include "common/work_progress.h"

namespace {

using namespace bm3d::detail;

struct Reports {
    std::vector<bm3d::BuildProgress> all;
    ProgressReporter::Callback callback() {
        return [this](const bm3d::BuildProgress& progress) { all.push_back(progress); };
    }
    std::vector<std::string> phases() const {
        std::vector<std::string> names;
        for (const auto& report : all)
            if (names.empty() || names.back() != report.phase)
                names.push_back(report.phase);
        return names;
    }
};

// One try of a model with textures, each phase told 10 steps of work
void tryOf(ProgressReporter& reporter, bool textures) {
    reporter.beginAttempt();
    reporter.work()->expect(10);
    for (int i = 0; i < 10; i++)
        reporter.work()->advance(1);
    reporter.meshRead(textures);
    if (textures) {
        reporter.begin(BuildPhase::ReadingTextures);
        reporter.work()->expect(10);
        for (int i = 0; i < 10; i++)
            reporter.work()->advance(1);
    }
    reporter.begin(BuildPhase::BuildingLevels);
    reporter.work()->expect(10);
    for (int i = 0; i < 10; i++)
        reporter.work()->advance(1);
    reporter.begin(BuildPhase::Saving);
    reporter.work()->expect(10);
    for (int i = 0; i < 10; i++)
        reporter.work()->advance(1);
}

TEST(ProgressReporter, thePhasesComeInOrderAndTheFractionOnlyGrows) {
    Reports reports;
    ProgressReporter reporter(reports.callback());
    tryOf(reporter, true);
    reporter.finish();
    EXPECT_EQ(reports.phases(), (std::vector<std::string>{"reading-mesh", "reading-textures", "building-levels", "saving"}));
    EXPECT_EQ(reports.all.front().fraction, 0.0);
    for (size_t i = 1; i < reports.all.size(); i++)
        EXPECT_GE(reports.all[i].fraction, reports.all[i - 1].fraction) << i;
    for (const auto& report : reports.all) {
        EXPECT_GE(report.fraction, 0.0);
        EXPECT_LE(report.fraction, 1.0);
    }
}

TEST(ProgressReporter, onlyTheEndOfABuildThatSucceededIsOne) {
    Reports reports;
    ProgressReporter reporter(reports.callback());
    tryOf(reporter, true);
    // all the work of every phase is done, and the build has not said it is
    for (const auto& report : reports.all)
        EXPECT_LT(report.fraction, 1.0);
    EXPECT_GT(reports.all.back().fraction, 0.99);
    reporter.finish();
    EXPECT_EQ(reports.all.back().fraction, 1.0);
    EXPECT_STREQ(reports.all.back().phase, "saving");
    for (size_t i = 0; i + 1 < reports.all.size(); i++)
        EXPECT_LT(reports.all[i].fraction, 1.0);
}

TEST(ProgressReporter, aModelWithoutTexturesHasNoReadingOfTexturesAndTheirShareGoesToTheOthers) {
    Reports with, without;
    ProgressReporter a(with.callback()), b(without.callback());
    tryOf(a, true);
    tryOf(b, false);
    EXPECT_EQ(without.phases(), (std::vector<std::string>{"reading-mesh", "building-levels", "saving"}));
    auto start = [](const Reports& r, const char* phase) {
        for (const auto& report : r.all)
            if (std::string(report.phase) == phase)
                return report.fraction;
        return -1.0;
    };
    // the mesh has the same share, whether there are textures to come or not
    EXPECT_EQ(start(with, "reading-textures"), start(without, "building-levels"));
    EXPECT_GT(start(with, "building-levels"), start(without, "building-levels"));
    // and the levels take more of the build than they do with the textures
    EXPECT_GT(start(without, "saving") - start(without, "building-levels"), start(with, "saving") - start(with, "building-levels"));
}

// A try that fails and is made again: the phases begin again from the first, and the fraction keeps
// the value it had until the new try is past it
TEST(ProgressReporter, aTryMadeAgainStartsFromTheFirstPhaseAndKeepsTheFractionItHad) {
    Reports reports;
    ProgressReporter reporter(reports.callback());
    reporter.beginAttempt();
    reporter.work()->expect(10);
    reporter.work()->advance(10);
    reporter.meshRead(true);
    reporter.begin(BuildPhase::ReadingTextures);
    reporter.work()->expect(4);
    reporter.work()->advance(3);
    reporter.begin(BuildPhase::BuildingLevels);
    reporter.work()->expect(100);
    reporter.work()->advance(60);
    const double reached = reports.all.back().fraction;
    const size_t before = reports.all.size();

    reporter.beginAttempt();  // the second try, which reads no textures
    ASSERT_EQ(reports.all.size(), before + 1);
    EXPECT_STREQ(reports.all.back().phase, "reading-mesh");
    EXPECT_EQ(reports.all.back().fraction, reached);
    reporter.work()->expect(10);
    reporter.work()->advance(10);
    reporter.meshRead(false);
    reporter.begin(BuildPhase::BuildingLevels);
    reporter.work()->expect(100);
    reporter.work()->advance(10);
    EXPECT_EQ(reports.all.back().fraction, reached) << "below what the first try reached: not reported again";
    for (size_t i = 1; i < reports.all.size(); i++)
        EXPECT_GE(reports.all[i].fraction, reports.all[i - 1].fraction) << i;
    reporter.work()->advance(90);
    EXPECT_GT(reports.all.back().fraction, reached);
    EXPECT_STREQ(reports.all.back().phase, "building-levels");
}

// Work that a phase did not expect (the estimate of the levels is a guess) does not carry its fraction
// into the next phase
TEST(ProgressReporter, aPhaseThatHasMoreWorkThanItExpectedStaysInsideItsShare) {
    Reports reports;
    ProgressReporter reporter(reports.callback());
    reporter.beginAttempt();
    reporter.meshRead(true);
    reporter.begin(BuildPhase::BuildingLevels);
    const double start = reports.all.back().fraction;
    reporter.work()->expect(10);
    reporter.work()->advance(1000);
    const double end = reports.all.back().fraction;
    reporter.begin(BuildPhase::Saving);
    EXPECT_LE(end, reports.all.back().fraction);
    EXPECT_GT(end, start);
    EXPECT_LE(end, PhasePlan::forModel(true).start[int(BuildPhase::Saving)]);
}

TEST(ProgressReporter, withoutACallbackNothingIsAskedOfTheStagesAndNothingHappens) {
    ProgressReporter reporter{ProgressReporter::Callback()};
    EXPECT_EQ(reporter.work(), nullptr);
    reporter.beginAttempt();
    reporter.meshRead(true);
    reporter.begin(BuildPhase::Saving);
    reporter.finish();
}

TEST(ProgressReporter, theFunctionOfTheCallerThatThrowsStopsTheCall) {
    int calls = 0;
    ProgressReporter reporter([&](const bm3d::BuildProgress&) {
        if (++calls == 2)
            throw std::runtime_error("stop");
    });
    reporter.beginAttempt();
    reporter.work()->expect(10);
    EXPECT_THROW(reporter.work()->advance(5), std::runtime_error);
}

TEST(ProgressReporter, thePlanHasThePhasesInOrderFromZeroToOne) {
    for (const bool textures : {true, false}) {
        const PhasePlan plan = PhasePlan::forModel(textures);
        EXPECT_EQ(plan.start[0], 0.0);
        EXPECT_EQ(plan.start[4], 1.0);
        for (int i = 1; i < 5; i++)
            EXPECT_GE(plan.start[i], plan.start[i - 1]) << i;
        EXPECT_GT(plan.start[int(BuildPhase::ReadingTextures)], 0.0);
    }
    // a model without textures gives the phase of the textures no room
    const PhasePlan none = PhasePlan::forModel(false);
    EXPECT_EQ(none.start[int(BuildPhase::ReadingTextures)], none.start[int(BuildPhase::BuildingLevels)]);
}

TEST(PlannedTriangles, aModelThatEachLevelHalvesHasTwiceTheTrianglesOfItsFirstLevel) {
    const uint64_t planned = HierarchyBuilder::plannedTriangles(1000000, 0, 0.5f, 4096);
    EXPECT_GT(planned, 1900000u);
    EXPECT_LT(planned, 2000000u);
}

TEST(PlannedTriangles, theLevelsThatKeepTheTrianglesCountTheirTrianglesAgain) {
    EXPECT_EQ(HierarchyBuilder::plannedTriangles(1000, 3, 0.5f, 4096), 3000u);
    const uint64_t planned = HierarchyBuilder::plannedTriangles(100000, 2, 0.5f, 4096);
    EXPECT_GT(planned, 100000u * 2 + 100000u);
    EXPECT_LT(planned, 100000u * 4);
}

TEST(PlannedTriangles, aModelThatFitsTheTopIsOneLevelAndAScalingOfOneEnds) {
    // the level that is being made is counted, and what it is simplified to is within the top
    EXPECT_EQ(HierarchyBuilder::plannedTriangles(2000, 0, 0.5f, 4096), 2000u);
    EXPECT_GT(HierarchyBuilder::plannedTriangles(1000000, 0, 1.0f, 4096), 0u);  // ends: no endless loop
}

}  // namespace
