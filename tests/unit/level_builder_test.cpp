// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The nodes of a level are made on several threads and put in the graph in the order of the nodes
// on the calling thread. The warnings they give come to the logger on that thread, in that order,
// and a node that fails ends the build with the failure of the first node that failed, whatever the
// stage it failed in and whichever thread got there first, after the warnings of the nodes up to it.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "build/build_settings.h"
#include "build/input_reader.h"
#include "build/kdtree.h"
#include "build/model_builder.h"
#include "common/error.h"
#include "io/mesh/meshstream.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

// Enough triangles for several nodes in the first level
constexpr int kNodeFaces = 400;
constexpr int kWaveSquares = 40;  // 3200 triangles: 8 nodes or more
constexpr int kGridCells = 40;

size_t threadsOfTheProcess() {
#ifdef __linux__
    size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
        (void)entry;
        count++;
    }
    return count;
#else
    return 0;
#endif
}

struct Outcome {
    std::vector<std::string> warnings;
    // the threads the logger was called on
    std::set<std::thread::id> loggerThreads;
    // what the build threw, empty when it did not
    std::string error;
    size_t nodes = 0;
    uint64_t budgetPeak = 0;
    uint64_t budgetLimit = 0;
};

// What the first level of a model needs to be built, the way the pipeline gives it
struct Model {
    // Spilling: the memory of the builder holds none of the tiles of the texture
    enum Kind { Plain, Textured, Spilling };

    explicit Model(Kind modelKind): kind(modelKind) {
        if (kind == Plain) {
            writeTextFile(dir.file("model.obj"), objOf(waveTriangles(kWaveSquares)));
            input = dir.file("model.obj");
        } else {
            const int side = kind == Spilling ? 2048 : 256;
            writeBmp(dir.file("texture.bmp"), makeRaster(side, side, 3, [](int band, int x, int y) {
                         return double((x * 7 + y * 13 + band * 50) % 256);
                     }));
            writeGridModel(dir.path(), kGridCells, "texture.bmp");
            input = dir.file("grid.obj");
        }
    }

    // Builds the model on `threads` threads, `probe` called at the start of each stage of each node
    Outcome build(int threads, const LevelBuilder::StageProbe& probe,
                  uint64_t threadMemory = BuildWorkers::kBytesPerThread) const {
        Outcome outcome;
        std::mutex mutex;
        const Logger logger = [&](const std::string& message) {
            std::lock_guard<std::mutex> lock(mutex);
            outcome.warnings.push_back(message);
            outcome.loggerThreads.insert(std::this_thread::get_id());
        };
        BuildSettings settings;
        settings.nodeFaces = kNodeFaces;
        settings.threadMemory = threadMemory;
        if (kind == Spilling)
            settings.ramBufferMb = 4;
        const std::string scratch = pathToUtf8(dir.makeDir("scratch" + std::to_string(threads)));
        StreamSoup stream(scratch + "/stream");
        stream.setMaxMemory(settings.buildMemory());
        readMesh(stream, pathToUtf8(input));
        VertexLayout layout;
        layout.normals = true;
        layout.colors = stream.hasColors();
        layout.texCoords = stream.hasTextures();
        if (!layout.texCoords)
            stream.textures.clear();
        KDTreeSoup tree(scratch + "/tree", settings.adaptive);
        try {
            ModelBuilder model(settings, threads, layout, ColorSource::Vertices, scratch, logger);
            model.setStageProbe(probe);
            if (layout.texCoords)
                model.addTextures(stream.textures);
            tree.setMaxMemory(settings.treeMemory());
            tree.setMaxWeight(settings.nodeFaces);
            tree.texelWeight = settings.texelWeight(settings.nodeFaces);
            tree.maxTiledTexels = settings.nodeTextureTexels();
            tree.setTrianglesPerBlock(settings.nodeFaces);
            model.build(tree, stream);
            outcome.budgetPeak = model.workers().budget.peak();
            outcome.budgetLimit = model.workers().budget.limit();
        } catch (const std::exception& e) {
            outcome.error = e.what();
        }
        return outcome;
    }

    Kind kind;
    TempDir dir;
    fs::path input;
};

const char* nameOf(NodeStage stage) {
    switch (stage) {
    case NodeStage::Start: return "start";
    case NodeStage::Prepare: return "prepare";
    default: return "compose";
    }
}

// A probe that says what each node gives at the first level (the first time each stage of a cell is
// seen): `warnAt` is the cells that warn at the start of their first stage, `failures` the cells and
// stages that fail, after the warning
struct Script {
    std::set<unsigned> warnAt;
    std::vector<std::pair<unsigned, NodeStage>> failures;

    // The first level has this many cells: each is seen by the first stage of its node
    size_t cells() const {
        std::lock_guard<std::mutex> lock(seen_->mutex);
        size_t count = 0;
        for (const auto& [block, stage] : seen_->stages)
            count += stage == int(NodeStage::Prepare) ? 1 : 0;
        return count;
    }

    LevelBuilder::StageProbe probe() {
        const std::shared_ptr<Seen> seen = seen_;
        return [this, seen](unsigned block, NodeStage stage, const Logger& warnings) {
            {
                std::lock_guard<std::mutex> lock(seen->mutex);
                // only the first level: the cells are numbered again at each level
                if (!seen->stages.insert({block, int(stage)}).second)
                    return;
            }
            if (warnAt.count(block) && stage != NodeStage::Start)
                warn(warnings, "cell " + std::to_string(block) + (stage == NodeStage::Prepare ? " prepared" : " composed"));
            for (const auto& [failing, failingStage] : failures)
                if (failing == block && failingStage == stage)
                    throw Error("cell " + std::to_string(block) + " failed at " + nameOf(stage));
        };
    }

private:
    struct Seen {
        std::mutex mutex;
        std::set<std::pair<unsigned, int>> stages;
    };
    std::shared_ptr<Seen> seen_ = std::make_shared<Seen>();
};

class LevelBuilderOrder : public ::testing::TestWithParam<Model::Kind> {};

INSTANTIATE_TEST_SUITE_P(Kinds, LevelBuilderOrder, ::testing::Values(Model::Plain, Model::Textured),
                         [](const ::testing::TestParamInfo<Model::Kind>& info) { return info.param == Model::Plain ? "plain" : "textured"; });

TEST_P(LevelBuilderOrder, aBuildThatWarnsNowhereCallsTheLoggerNever) {
    const Model model(GetParam());
    for (int threads : {1, 4}) {
        Script script;
        const Outcome outcome = model.build(threads, script.probe());
        EXPECT_EQ(outcome.error, "") << threads;
        EXPECT_TRUE(outcome.warnings.empty());
        // the tests that follow name the cells 1 to 7: the first level has them
        EXPECT_GE(script.cells(), 9u);
    }
}

TEST_P(LevelBuilderOrder, theWarningsOfTheNodesComeOnTheCallingThreadInTheOrderOfTheNodes) {
    const Model model(GetParam());
    for (int threads : {1, 2, 16}) {
        // two cells warn, and the later one is the first to run on the threads: it has the smaller work
        Script script;
        script.warnAt = {5, 2};
        const Outcome outcome = model.build(threads, script.probe());
        ASSERT_EQ(outcome.error, "") << threads << " threads";
        // each warns where its stages start; the textured nodes have two stages that warn, the plain ones too
        const std::vector<std::string> expected = {"cell 2 prepared", "cell 2 composed", "cell 5 prepared", "cell 5 composed"};
        EXPECT_EQ(outcome.warnings, expected) << threads << " threads";
        EXPECT_EQ(outcome.loggerThreads, std::set<std::thread::id>{std::this_thread::get_id()}) << threads << " threads";
    }
}

TEST_P(LevelBuilderOrder, theFailureIsTheFirstNodesWhateverTheStagesOfTheTwoThatFailed) {
    const Model model(GetParam());
    for (int threads : {1, 2, 16}) {
        for (const auto& [firstStage, secondStage] : {std::make_pair(NodeStage::Compose, NodeStage::Prepare),
                                                      std::make_pair(NodeStage::Prepare, NodeStage::Compose),
                                                      std::make_pair(NodeStage::Prepare, NodeStage::Prepare),
                                                      std::make_pair(NodeStage::Compose, NodeStage::Compose)}) {
            Script script;
            script.warnAt = {1, 3, 4, 7};
            script.failures = {{7, secondStage}, {3, firstStage}};
            const Outcome outcome = model.build(threads, script.probe());
            const std::string stage = firstStage == NodeStage::Prepare ? "prepare" : "compose";
            EXPECT_EQ(outcome.error, "cell 3 failed at " + stage) << threads << " threads";
            // the warnings of the nodes up to the one that failed, and its own before it failed: the nodes
            // that come after it said nothing, whichever of them ran first
            const std::vector<std::string> expected = firstStage == NodeStage::Prepare
                ? std::vector<std::string>{"cell 1 prepared", "cell 1 composed", "cell 3 prepared"}
                : std::vector<std::string>{"cell 1 prepared", "cell 1 composed", "cell 3 prepared", "cell 3 composed"};
            EXPECT_EQ(outcome.warnings, expected) << threads << " threads, stages " << int(firstStage) << " and " << int(secondStage);
        }
    }
}

TEST_P(LevelBuilderOrder, aNodeThatFailsEarlyDoesNotHideAnEarlierNodeThatFailsLater) {
    const Model model(GetParam());
    for (int threads : {1, 16}) {
        Script script;
        script.failures = {{2, NodeStage::Compose}, {3, NodeStage::Prepare}};
        const Outcome outcome = model.build(threads, script.probe());
        EXPECT_EQ(outcome.error, "cell 2 failed at compose") << threads << " threads";
    }
}

TEST_P(LevelBuilderOrder, aNodeWhoseTrianglesCannotBeReadDoesNotHideAnEarlierNodeThatFailsLater) {
    // the triangles of a cell are read on the calling thread, which is ahead of the threads that make the nodes before it
    const Model model(GetParam());
    for (int threads : {1, 2, 16}) {
        for (NodeStage earlier : {NodeStage::Prepare, NodeStage::Compose}) {
            Script script;
            script.warnAt = {1, 2, 4};
            script.failures = {{2, earlier}, {3, NodeStage::Start}};
            const Outcome outcome = model.build(threads, script.probe());
            EXPECT_EQ(outcome.error, std::string("cell 2 failed at ") + nameOf(earlier)) << threads << " threads";
            std::vector<std::string> expected = {"cell 1 prepared", "cell 1 composed", "cell 2 prepared"};
            if (earlier == NodeStage::Compose)
                expected.push_back("cell 2 composed");
            EXPECT_EQ(outcome.warnings, expected) << threads << " threads";
        }
    }
}

TEST_P(LevelBuilderOrder, aNodeWhoseTrianglesCannotBeReadIsTheFailureOfTheBuildAfterTheWarningsOfTheNodesBeforeIt) {
    const Model model(GetParam());
    for (int threads : {1, 2, 16}) {
        Script script;
        script.warnAt = {1, 2, 4};
        script.failures = {{3, NodeStage::Start}, {5, NodeStage::Start}};
        const Outcome outcome = model.build(threads, script.probe());
        EXPECT_EQ(outcome.error, "cell 3 failed at start") << threads << " threads";
        EXPECT_EQ(outcome.warnings, (std::vector<std::string>{"cell 1 prepared", "cell 1 composed", "cell 2 prepared", "cell 2 composed"})) << threads << " threads";
    }
}

TEST_P(LevelBuilderOrder, everyThreadIsStoppedWhenTheBuildEndsWhetherItSucceedsOrFails) {
    const Model model(GetParam());
    // a first build with threads, so that what a process starts for its own use with its first thread (the
    // thread sanitizer has one) is not counted
    model.build(2, Script().probe());
    for (int i = 0; i < 20; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const size_t before = threadsOfTheProcess();
    for (bool fail : {false, true}) {
        Script script;
        if (fail)
            script.failures = {{2, NodeStage::Compose}};
        const Outcome outcome = model.build(8, script.probe());
        EXPECT_EQ(outcome.error.empty(), !fail);
#ifdef __linux__
        // the kernel takes a joined thread off the list a moment after the join returns
        for (int i = 0; i < 1000 && threadsOfTheProcess() != before; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        EXPECT_EQ(threadsOfTheProcess(), before) << (fail ? "a failed build" : "a build that succeeded");
#endif
    }
    (void)before;
}

// The build ends while the tiles of the nodes behind the one that fails are still to be read back, and the
// nodes wait for them: none of it is kept (the leak sanitizer sees what is), and the threads are gone
TEST(LevelBuilderMemory, aBuildThatFailsLetsGoOfTheTilesThatWereNotReadBackAndOfTheNodesThatWaitForThem) {
    const Model model(Model::Spilling);
    for (int threads : {1, 2, 16}) {
        const Outcome outcome = model.build(threads, [](unsigned block, NodeStage stage, const Logger&) {
            if (stage != NodeStage::Compose)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(block == 0 ? 60 : 100));
            if (block == 0)
                throw Error("the first node fails");
        });
        EXPECT_EQ(outcome.error, "the first node fails") << threads << " threads";
    }
}

TEST(LevelBuilderMemory, theWorkInFlightIsHeldToTheBudget) {
    const Model model(Model::Textured);
    const LevelBuilder::StageProbe nothing = [](unsigned, NodeStage, const Logger&) {};
    constexpr int kThreads = 8;
    // what one node takes at most: with one thread there is never more than one
    const Outcome alone = model.build(1, nothing);
    ASSERT_EQ(alone.error, "");
    ASSERT_GT(alone.budgetPeak, 0u);
    const uint64_t limit = alone.budgetPeak / 2;

    // Without a limit the nodes of a level come up to their last stage together: the first wait there, with
    // what they hold, for the ones behind them (not on the calling thread, which is the one that brings them)
    const std::thread::id caller = std::this_thread::get_id();
    constexpr int kTogether = 5;
    std::mutex mutex;
    std::condition_variable changed;
    int waiting = 0;
    const LevelBuilder::StageProbe together = [&](unsigned, NodeStage stage, const Logger&) {
        if (stage != NodeStage::Compose || std::this_thread::get_id() == caller)
            return;
        std::unique_lock<std::mutex> lock(mutex);
        waiting++;
        changed.notify_all();
        EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(20), [&] { return waiting >= kTogether; }));
    };
    const Outcome unbounded = model.build(kThreads, together, uint64_t(1) << 40);
    ASSERT_EQ(unbounded.error, "");
    EXPECT_GT(unbounded.budgetPeak, limit + alone.budgetPeak) << "nodes enough in flight for the limit to hold some back";

    const LevelBuilder::StageProbe slow = [](unsigned, NodeStage stage, const Logger&) {
        if (stage == NodeStage::Compose)
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
    };
    const Outcome bounded = model.build(kThreads, slow, limit / kThreads);
    ASSERT_EQ(bounded.error, "");
    EXPECT_LE(bounded.budgetLimit, limit);
    EXPECT_GT(bounded.budgetPeak, 0u);
    // what is reserved while a node is prepared may come on top of it (see ByteBudget::Own)
    EXPECT_LE(bounded.budgetPeak, limit + alone.budgetPeak);
}

TEST(LevelBuilderOrder, aBuildWithOneThreadStartsNoThread) {
    const Model model(Model::Textured);
    const size_t before = threadsOfTheProcess();
    std::atomic<size_t> most{0};
    Script script;
    auto inner = script.probe();
    const Outcome outcome = model.build(1, [&](unsigned block, NodeStage stage, const Logger& warnings) {
        size_t now = threadsOfTheProcess();
        size_t seen = most.load();
        while (now > seen && !most.compare_exchange_weak(seen, now)) {
        }
        inner(block, stage, warnings);
    });
    EXPECT_EQ(outcome.error, "");
#ifdef __linux__
    // every stage of every node ran with the threads the process had before the build
    EXPECT_EQ(most.load(), before);
#else
    (void)before;
#endif
}

}  // namespace
