// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The program under the conditions a supervisor creates: its output pipe closed, the process killed
// in the middle of a build, a temporary folder that takes no file, textures that cannot be read.
// Whatever the number of threads, the answer is the same (the same exit code and message), and a
// build that does not end leaves the output it replaced as it was and no file next to it.

#ifndef _WIN32

#include <sys/stat.h>

#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d_file.h"
#include "cli_support.h"
#include "env_var_guard.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

const std::vector<int> kThreads = {1, 4, 16};

struct Folders {
    TempDir dir;
    fs::path in = dir.makeDir("in");
    fs::path out = dir.makeDir("out");

    std::string input(const std::string& name) const { return pathToUtf8(in / name); }
    std::string output(const std::string& name = "model.bm3d") const { return pathToUtf8(out / name); }
};

// A model whose build takes some seconds on one thread, and the file of an earlier run that a
// failed build must not touch
void writeLongBuild(const Folders& f) {
    writeBinaryFile(f.in / "large.stl", binaryStl(waveTriangles(500)));
    writeBinaryFile(f.out / "model.bm3d", "the output of an earlier run");
}

// The file of the output is written under the name of the output and ".part" and renamed when it is whole, so
// that a build stopped while it writes leaves that one file beside the earlier output, and none stopped before
void expectEarlierOutputAlone(const Folders& f, const std::string& input, bool writing) {
    std::vector<std::string> names = f.dir.list("out");
    if (writing && names.size() == 2)
        EXPECT_EQ(names[1], "model.bm3d.part");
    else
        EXPECT_EQ(names, std::vector<std::string>{"model.bm3d"});
    EXPECT_EQ(f.dir.list(input), std::vector<std::string>{"large.stl"}) << "nothing is made next to the input";
    EXPECT_EQ(readBinaryFile(f.out / "model.bm3d"), "the output of an earlier run");
}

// The program is run with its progress lines going to a named pipe that a shell reads, and the shell sends
// `signal` to it at the `count`th line of `phase`: the build is stopped in a place of the build the test names,
// not after a time. The shell prints how the program ended (128 + the signal when the signal ended it).
std::string killedAt(const Folders& f, const std::string& signal, const std::string& phase, int count, int threads) {
    const std::string script =
        "exe=\"$0\"; signal=$1; fifo=$2; phase=$3; count=$4; shift 4\n"
        "\"$exe\" \"$@\" >\"$fifo\" 2>/dev/null & pid=$!\n"
        "seen=0\n"
        "while read line; do\n"
        "  case \"$line\" in *\" $phase\") seen=$((seen + 1)); if [ $seen -ge $count ]; then kill -$signal $pid; break; fi;; esac\n"
        "done <\"$fifo\"\n"
        "wait $pid; echo $?\n";
    const fs::path fifo = f.dir.file("progress.fifo");
    EXPECT_EQ(mkfifo(pathToUtf8(fifo).c_str(), 0600), 0);
    const ProcessResult r = runProcess("/bin/sh", {"-c", script, pathToUtf8(bm3dExecutable()), signal, pathToUtf8(fifo), phase,
                                                   std::to_string(count), "--threads", std::to_string(threads), "--progress",
                                                   f.input("large.stl"), f.output()});
    EXPECT_EQ(r.exitCode, 0) << r.output();
    fs::remove(fifo);
    return r.out;
}

TEST(CliConditions, aProcessKilledInTheMiddleOfABuildLeavesTheEarlierOutputAndNothingElse) {
    struct Case {
        const char* signal;
        const char* phase;
        int count;
        int threads;
    };
    const std::vector<Case> cases = {
        {"KILL", "reading-mesh", 1, 1}, {"KILL", "building-levels", 10, 1}, {"KILL", "building-levels", 10, 8},
        {"TERM", "building-levels", 10, 4}, {"KILL", "saving", 3, 1}, {"KILL", "saving", 3, 8}, {"TERM", "saving", 3, 4},
    };
    for (const Case& c : cases) {
        Folders f;
        writeBinaryFile(f.in / "large.stl", binaryStl(waveTriangles(300)));
        writeBinaryFile(f.out / "model.bm3d", "the output of an earlier run");
        const fs::path scratch = f.dir.makeDir("scratch");
        const TemporaryFolderGuard temporary(pathToUtf8(scratch));
        const std::string context = std::string(c.signal) + " at line " + std::to_string(c.count) + " of " + c.phase + ", " + std::to_string(c.threads) + " threads";
        EXPECT_EQ(killedAt(f, c.signal, c.phase, c.count, c.threads), std::string(c.signal) == "KILL" ? "137\n" : "143\n") << context;
        expectEarlierOutputAlone(f, "in", std::string(c.phase) == "saving");
        EXPECT_TRUE(f.dir.list("scratch").empty()) << context;
        // and the next build of the output ends, replaces the earlier one and takes the part file away
        const ProcessResult again = runBm3d({"--threads", "2", f.input("large.stl"), f.output()});
        EXPECT_EQ(again.exitCode, 0) << context << "\n" << again.output();
        EXPECT_EQ(f.dir.list("out"), std::vector<std::string>{"model.bm3d"}) << context;
        EXPECT_GT(readBm3dFile(f.out / "model.bm3d").nNodes, 0u) << context;
    }
}

TEST(CliConditions, anOutputPipeThatIsClosedByTheReaderStopsTheBuildWithoutAPartialOutput) {
    Folders f;
    writeLongBuild(f);
    // the reader takes the first line and goes: the next line the program prints is a write to a closed pipe
    const ProcessResult r = runProcess("/bin/sh", {"-c", "\"$0\" \"$@\" 2>/dev/null | head -n 1 >/dev/null",
                                                   pathToUtf8(bm3dExecutable()), "--progress", "--threads", "1",
                                                   f.input("large.stl"), f.output()});
    EXPECT_EQ(r.exitCode, 0) << r.output();
    const std::vector<std::string> names = f.dir.list("out");
    ASSERT_EQ(names, std::vector<std::string>{"model.bm3d"}) << "a scratch file or a part file is left";
    // either the build ended before the pipe broke and the file is whole, or it did not and the old file is there
    const std::string content = readBinaryFile(f.out / "model.bm3d");
    if (content != "the output of an earlier run") {
        EXPECT_GT(readBm3dFile(f.out / "model.bm3d").nNodes, 0u);
    }
}

TEST(CliConditions, aStandardOutputThatIsClosedDoesNotChangeTheExitCodeOrTheFile) {
    Folders f;
    writeBinaryFile(f.in / "small.stl", binaryStl(waveTriangles(60)));
    const ProcessResult reference = runBm3d({"--threads", "2", f.input("small.stl"), f.output("reference.bm3d")});
    ASSERT_EQ(reference.exitCode, 0) << reference.output();
    for (const char* progress : {"--progress", "--threads"}) {
        const std::string name = std::string("closed") + (progress[2] == 'p' ? "-progress" : "") + ".bm3d";
        // `--threads 2` twice would be refused: the second option is the number of threads in one case and the flag in the other
        const std::vector<std::string> options = progress[2] == 'p' ? std::vector<std::string>{"--threads", "2", "--progress"}
                                                                    : std::vector<std::string>{"--threads", "2"};
        std::vector<std::string> arguments = {"-c", "exec \"$0\" \"$@\" >&-", pathToUtf8(bm3dExecutable())};
        arguments.insert(arguments.end(), options.begin(), options.end());
        arguments.push_back(f.input("small.stl"));
        arguments.push_back(f.output(name));
        const ProcessResult r = runProcess("/bin/sh", arguments);
        EXPECT_EQ(r.exitCode, 0) << name << "\n" << r.output();
        EXPECT_EQ(readBm3dFile(f.out / name).contentHash, readBm3dFile(f.out / "reference.bm3d").contentHash) << name;
    }
}

// What a build that fails says is the same on every number of threads: the exit code, the message and the
// folder of the output
void expectTheSameFailureOnEveryNumberOfThreads(const Folders& f, const std::string& input, int exitCode, const std::string& mentions) {
    std::string first;
    for (int threads : kThreads) {
        const ProcessResult r = runBm3d({"--threads", std::to_string(threads), f.input(input), f.output()});
        EXPECT_EQ(r.exitCode, exitCode) << threads << " threads\n" << r.output();
        EXPECT_NE(r.err.find(mentions), std::string::npos) << threads << " threads\n" << r.err;
        if (threads == kThreads.front())
            first = r.err;
        else
            EXPECT_EQ(r.err, first) << threads << " threads";
        EXPECT_TRUE(f.dir.list("out").empty()) << threads << " threads";
    }
}

void writePicture(const fs::path& file, const std::string& extension, const Raster& raster) {
    if (extension == ".png")
        writePng(file, raster);
    else
        writeBmp(file, raster);
}

// Eight textures, of which the third and the sixth are the ones that fail
void writeEightTextures(const Folders& f, const std::function<void(int, const fs::path&)>& makeBad, const std::string& extension = ".bmp") {
    std::vector<std::string> names;
    for (int i = 0; i < 8; i++) {
        const std::string name = "texture" + std::to_string(i) + extension;
        names.push_back(name);
        if (i == 2 || i == 5)
            makeBad(i, f.in / name);
        else
            writePicture(f.in / name, extension, makeRaster(300, 300, 3, [i](int band, int x, int y) { return double((x + y * i + band) % 256); }));
    }
    writeSeveralTexturesModel(f.in, names);
}

TEST(CliConditions, aTextureThatIsMissingFailsAsOnOneThreadOnEveryNumberOfThreads) {
    Folders f;
    writeEightTextures(f, [](int, const fs::path&) { /* no file */ });
    expectTheSameFailureOnEveryNumberOfThreads(f, "several.obj", 2, "texture2.bmp");
}

TEST(CliConditions, aTextureOfZeroBytesFailsAsOnOneThreadOnEveryNumberOfThreads) {
    Folders f;
    writeEightTextures(f, [](int, const fs::path& file) { writeBinaryFile(file, ""); });
    expectTheSameFailureOnEveryNumberOfThreads(f, "several.obj", 2, "texture2.bmp");
}

TEST(CliConditions, aTextureThatIsCutShortFailsAsOnOneThreadOnEveryNumberOfThreads) {
    Folders f;
    writeEightTextures(f, [](int, const fs::path& file) {
        writePng(file, makeRaster(300, 300, 3, [](int, int x, int y) { return double((x * 7 + y * 13) % 256); }));
        std::string bytes = readBinaryFile(file);
        bytes.resize(bytes.size() / 3);
        writeBinaryFile(file, bytes);
    }, ".png");
    expectTheSameFailureOnEveryNumberOfThreads(f, "several.obj", 2, "texture2.png");
}

TEST(CliConditions, aTemporaryFolderThatTakesNoFileFailsAsOnOneThreadOnEveryNumberOfThreads) {
    Folders f;
    writeTextFile(f.in / "grid.obj", objOf(waveTriangles(100)));
    const fs::path notAFolder = f.dir.file("not-a-folder");
    writeTextFile(notAFolder, "");
    const TemporaryFolderGuard temporary(pathToUtf8(notAFolder));
    expectTheSameFailureOnEveryNumberOfThreads(f, "grid.obj", 1, "could not build");
}

TEST(CliConditions, anOutputFolderThatTakesNoFileFailsAsOnOneThreadOnEveryNumberOfThreads) {
    Folders f;
    writeBinaryFile(f.in / "small.stl", binaryStl(waveTriangles(100)));
    // no folder for the output: the scratch files are made next to it
    std::string first;
    for (int threads : kThreads) {
        const ProcessResult r = runBm3d({"--threads", std::to_string(threads), f.input("small.stl"), pathToUtf8(f.dir.file("absent/model.bm3d"))});
        EXPECT_EQ(r.exitCode, 1) << threads << " threads\n" << r.output();
        // the scratch file has a name of its own each time
        const std::string message = r.err.substr(0, r.err.find("bm3d_cache_"));
        if (threads == kThreads.front())
            first = message;
        else
            EXPECT_EQ(message, first) << threads << " threads";
        EXPECT_NE(r.err.find("could not build"), std::string::npos) << r.err;
    }
    EXPECT_FALSE(fs::exists(f.dir.file("absent")));
}

}  // namespace

#endif
