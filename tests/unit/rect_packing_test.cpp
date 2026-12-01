// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The packer of the charts of a node gives the places of the packer of VCGLib, which marks the cells that are
// taken one by one: the node textures, and so the file, are the same.

#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <vcg/space/rect_packer.h>

#include "build/rect_packing.h"

namespace {

using bm3d::detail::packRectangles;
using Sizes = std::vector<vcg::Point2i>;

void expectTheSamePlaces(const Sizes& sizes, int side) {
    const vcg::Point2i container(side, side);
    std::vector<vcg::Point2i> expected, places;
    vcg::Point2i expectedCovered, covered;
    const bool fits = vcg::RectPacker<float>::PackInt(sizes, container, expected, expectedCovered);
    ASSERT_EQ(packRectangles(sizes, container, places, covered), fits) << sizes.size() << " in " << side;
    if (!fits)
        return;
    ASSERT_EQ(places, expected) << sizes.size() << " in " << side;
    ASSERT_EQ(covered, expectedCovered) << sizes.size() << " in " << side;
}

TEST(RectPacking, thePlacesAreThoseOfThePackerThatMarksEveryCell) {
    std::mt19937 random(7);
    for (int round = 0; round < 4000; round++) {
        const int side = 20 + int(random() % 200);
        const int most = 1 + int(random() % unsigned(side - 1));
        const int tall = 1 + int(random() % unsigned(side - 1));
        Sizes sizes;
        const int count = 1 + int(random() % 60);
        for (int i = 0; i < count; i++)
            sizes.push_back({1 + int(random() % unsigned(most)), 1 + int(random() % unsigned(tall))});
        expectTheSamePlaces(sizes, side);
        if (HasFatalFailure())
            return;
    }
}

TEST(RectPacking, manySmallRectanglesAndAFewLargeOnes) {
    std::mt19937 random(11);
    for (int round = 0; round < 6; round++) {
        Sizes sizes;
        for (int i = 0; i < 2500; i++)
            sizes.push_back({3 + int(random() % 12), 3 + int(random() % 12)});
        for (int i = 0; i < round * 4; i++)
            sizes.push_back({10 + int(random() % 400), 10 + int(random() % 400)});
        expectTheSamePlaces(sizes, 1096);
        if (HasFatalFailure())
            return;
    }
}

TEST(RectPacking, tallAndWideStrips) {
    std::mt19937 random(13);
    for (int round = 0; round < 60; round++) {
        Sizes sizes;
        for (int i = 0; i < 80; i++)
            sizes.push_back(random() % 2 ? vcg::Point2i(1 + int(random() % 4), 100 + int(random() % 150))
                                         : vcg::Point2i(100 + int(random() % 150), 1 + int(random() % 4)));
        expectTheSamePlaces(sizes, 300 + int(random() % 300));
        if (HasFatalFailure())
            return;
    }
}

TEST(RectPacking, nothingAndOneRectangle) {
    expectTheSamePlaces({{5, 7}}, 16);
    std::vector<vcg::Point2i> places;
    vcg::Point2i covered;
    EXPECT_TRUE(packRectangles({}, {16, 16}, places, covered));
    EXPECT_TRUE(places.empty());
}

}  // namespace
