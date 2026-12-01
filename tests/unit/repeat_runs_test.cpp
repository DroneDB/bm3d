// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A texture that is repeated is read once for each run of pieces that are alike. What the cache gives for each piece,
// and what it holds after, must be what reading the pieces one by one gives: the tiles that it spilled come
// back with other pixels, and which those are depends on the order the tiles were asked for in.

#include <cstdint>
#include <list>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "build/repeat_runs.h"

namespace {

using bm3d::detail::RepeatRun;
using bm3d::detail::repeatRuns;

// The cache of tiles of the builder: the pixels of a tile are its own (0) until it is let go of, and those of the
// scratch file (1) after
class Cache {
public:
    Cache(int64_t room, std::vector<int64_t> bytes) : room_(room), bytes_(std::move(bytes)) {
        for (int tile = 0; tile < int(bytes_.size()); tile++)
            add(tile, 0);
    }

    int ask(int tile) {
        const auto found = held_.find(tile);
        if (found != held_.end()) {
            order_.remove(tile);
            order_.push_front(tile);
            return found->second;
        }
        add(tile, 1);
        return 1;
    }

    bool operator==(const Cache& other) const { return order_ == other.order_ && held_ == other.held_; }

private:
    void add(int tile, int pixels) {
        held_[tile] = pixels;
        order_.push_front(tile);
        used_ += bytes_[size_t(tile)];
        while (used_ > room_ && !order_.empty()) {
            used_ -= bytes_[size_t(order_.back())];
            held_.erase(order_.back());
            order_.pop_back();
        }
    }

    int64_t room_;
    std::vector<int64_t> bytes_;
    int64_t used_ = 0;
    std::map<int, int> held_;
    std::list<int> order_;
};

constexpr int kSide = 8;  // of a tile

// A chart of a texture of width x height, the rectangle (x, y, w, h) of its repeats
struct Chart {
    int width, height, x, y, w, h;
};

using Drawn = std::map<std::tuple<int, int, int>, int>;  // (x, y, tile) -> the pixels that were drawn

// Asks for the tiles of a piece, row by row, and notes what they gave for `columns` x `rows` pieces a period apart
void readPiece(const Chart& chart, const RepeatRun& row, const RepeatRun& column, Cache& cache, Drawn& drawn) {
    const int tilesAcross = (chart.width - 1) / kSide + 1;
    for (int ty = row.source / kSide; ty <= (row.source + row.length - 1) / kSide; ty++)
        for (int tx = column.source / kSide; tx <= (column.source + column.length - 1) / kSide; tx++) {
            const int tile = tx + ty * tilesAcross;
            const int pixels = cache.ask(tile);
            for (int j = 0; j < row.count; j++)
                for (int i = 0; i < column.count; i++)
                    drawn[{column.start + i * chart.width, row.start + j * chart.height, tile}] = pixels;
        }
}

// The runs with each piece on its own, as the texture was read one piece at a time
std::vector<RepeatRun> oneByOne(const std::vector<RepeatRun>& runs, int period) {
    std::vector<RepeatRun> pieces;
    for (const RepeatRun& run : runs)
        for (int i = 0; i < run.count; i++)
            pieces.push_back({run.start + i * period, run.source, run.length, 1});
    return pieces;
}

TEST(RepeatRuns, thePiecesCoverTheChartInOrder) {
    std::mt19937 random(3);
    for (int round = 0; round < 2000; round++) {
        const int period = 1 + int(random() % 40);
        const int origin = int(random() % 200) - 100;
        const int length = 1 + int(random() % 400);
        int at = 0;
        const std::vector<RepeatRun> runs = repeatRuns(period, origin, length);
        ASSERT_LE(runs.size(), 4u);
        for (const RepeatRun& piece : oneByOne(runs, period)) {
            ASSERT_EQ(piece.start, at);
            ASSERT_EQ(piece.source, (((origin + at) % period) + period) % period);
            ASSERT_GT(piece.length, 0);
            ASSERT_LE(piece.source + piece.length, period);
            // a piece is cut only by the edge of the texture or by the end of the chart
            ASSERT_TRUE(piece.source + piece.length == period || piece.start + piece.length == length);
            at += piece.length;
        }
        ASSERT_EQ(at, length);
    }
}

TEST(RepeatRuns, theCacheGivesAndHoldsWhatItDoesWhenThePiecesAreReadOneByOne) {
    std::mt19937 random(5);
    int spilled = 0, mixed = 0;
    for (int round = 0; round < 20000; round++) {
        Chart chart;
        chart.width = 1 + int(random() % 30);
        chart.height = 1 + int(random() % 30);
        chart.x = int(random() % 60) - 30;
        chart.y = int(random() % 60) - 30;
        chart.w = 1 + int(random() % 150);
        chart.h = 1 + int(random() % 150);
        // the tiles of the texture, those at its edges smaller, and some of other textures
        std::vector<int64_t> bytes;
        int64_t total = 0;
        for (int y = 0; y < chart.height; y += kSide)
            for (int x = 0; x < chart.width; x += kSide)
                bytes.push_back(int64_t(std::min(kSide, chart.width - x)) * std::min(kSide, chart.height - y));
        for (unsigned others = random() % 3; others > 0; others--)
            bytes.push_back(1 + int64_t(random() % 64));
        for (int64_t one : bytes)
            total += one;
        Cache pieces(int64_t(random() % uint64_t(total + 20)), bytes);
        Cache runs = pieces;

        const std::vector<RepeatRun> rows = repeatRuns(chart.height, chart.y, chart.h);
        const std::vector<RepeatRun> columns = repeatRuns(chart.width, chart.x, chart.w);
        Drawn expected, drawn;
        for (const RepeatRun& row : oneByOne(rows, chart.height))
            for (const RepeatRun& column : oneByOne(columns, chart.width))
                readPiece(chart, row, column, pieces, expected);
        for (const RepeatRun& row : rows)
            for (const RepeatRun& column : columns)
                readPiece(chart, row, column, runs, drawn);
        ASSERT_EQ(drawn, expected) << "round " << round;
        ASSERT_TRUE(runs == pieces) << "round " << round;

        std::set<int> kinds;
        for (const auto& [where, pixels] : expected)
            kinds.insert(pixels);
        spilled += kinds.count(1) ? 1 : 0;
        mixed += kinds.size() == 2 ? 1 : 0;
    }
    EXPECT_GT(spilled, 1000) << "tiles that came back from the scratch file";
    EXPECT_GT(mixed, 100) << "charts that were drawn from both";
}

}  // namespace
