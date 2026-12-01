// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The file does not depend on how the threads of the build are scheduled: the same model, far from
// zero (the coordinates of a web map and of a UTM zone, so that the origin is in the file), built on one
// thread and on sixteen while other threads keep the processors busy, gives the same content hash, and
// two builds of the same thread count give the same bytes.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "bm3d_file.h"
#include "cli_support.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3dtest;

// Threads that do nothing but use a processor, for as long as the object lives
class Load {
public:
    explicit Load(int threads) {
        for (int i = 0; i < threads; i++)
            threads_.emplace_back([this, i] {
                volatile uint64_t x = uint64_t(i) + 1;
                while (!stop_.load(std::memory_order_relaxed))
                    x = x * 6364136223846793005ull + 1442695040888963407ull;
            });
    }
    ~Load() {
        stop_ = true;
        for (std::thread& t : threads_)
            t.join();
    }

private:
    std::atomic<bool> stop_{false};
    std::vector<std::thread> threads_;
};

std::string readAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A cells x cells grid of squares with a relief, its first vertex at (x0, y0, 20), over a texture of
// 1024 pixels cut in three by material
void writeFarGrid(const fs::path& folder, int cells, double x0, double y0) {
    std::ostringstream obj, mtl;
    obj.precision(12);
    obj << "mtllib far.mtl\n";
    for (int m = 0; m < 3; m++)
        mtl << "newmtl m" << m << "\nKd 1 1 1\nmap_Kd texture" << m << ".bmp\n";
    for (int i = 0; i <= cells; i++)
        for (int j = 0; j <= cells; j++)
            obj << "v " << x0 + i * 0.5 << " " << y0 + j * 0.5 << " " << 20 + 3 * std::sin(i / 7.0) * std::cos(j / 5.0) << "\n";
    for (int i = 0; i <= cells; i++)
        for (int j = 0; j <= cells; j++)
            obj << "vt " << double(i) / cells << " " << double(j) / cells << "\n";
    auto id = [cells](int i, int j) { return i * (cells + 1) + j + 1; };
    for (int i = 0; i < cells; i++) {
        obj << "usemtl m" << i * 3 / cells << "\n";
        for (int j = 0; j < cells; j++) {
            const int a = id(i, j), b = id(i + 1, j), c = id(i + 1, j + 1), d = id(i, j + 1);
            obj << "f " << a << "/" << a << " " << b << "/" << b << " " << c << "/" << c << "\n";
            obj << "f " << a << "/" << a << " " << c << "/" << c << " " << d << "/" << d << "\n";
        }
    }
    writeTextFile(folder / "far.obj", obj.str());
    writeTextFile(folder / "far.mtl", mtl.str());
}

struct Far {
    const char* name;
    double x, y;
};

TEST(LoadedDeterminism, aModelFarFromZeroIsTheSameOnOneAndOnSixteenThreadsWhileTheProcessorsAreBusy) {
    // an upper limit on what the test uses: 8 threads of load and the 16 of the build
    const int busy = 8;
    for (const Far& model : {Far{"web map", 1200133.06, 8179735.03}, Far{"UTM", 500000.25, 4649776.5}}) {
        TempDir dir;
        for (int m = 0; m < 3; m++)
            writeBmp(dir.file("texture" + std::to_string(m) + ".bmp"), makeRaster(512, 512, 3, [m](int band, int x, int y) {
                return double((x * (m + 2) + y * 5 + band * 40) % 256);
            }));
        writeFarGrid(dir.path(), 110, model.x, model.y);

        struct Run {
            int threads;
            const char* name;
        };
        std::vector<std::string> bytes;
        std::vector<std::string> hashes;
        {
            Load load(busy);
            for (const Run& run : {Run{1, "one"}, Run{16, "sixteen-a"}, Run{16, "sixteen-b"}, Run{3, "three"}}) {
                const fs::path out = dir.file(std::string(run.name) + ".bm3d");
                const ProcessResult r = runBm3d({"--threads", std::to_string(run.threads), pathToUtf8(dir.file("far.obj")), pathToUtf8(out)});
                ASSERT_EQ(r.exitCode, 0) << model.name << "\n" << r.output();
                bytes.push_back(readAll(out));
                hashes.push_back(readBm3dFile(out).contentHash);
            }
        }
        EXPECT_NE(bytes[0].find("bm3dOrigin"), std::string::npos) << model.name << ": the model is far enough for an origin";
        EXPECT_EQ(hashes[0].size(), 64u);
        EXPECT_EQ(hashes[1], hashes[0]) << model.name << ": 16 threads against 1";
        EXPECT_EQ(hashes[3], hashes[0]) << model.name << ": 3 threads against 1";
        EXPECT_EQ(bytes[1], bytes[2]) << model.name << ": two builds on 16 threads";
        EXPECT_GT(readBm3dFile(dir.file("one.bm3d")).nNodes, 4u);
    }
}

}  // namespace
