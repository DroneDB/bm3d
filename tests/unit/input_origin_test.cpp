// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The origin of the positions of a model (src/io/mesh/input_origin.h): set by the first position
// placed, per axis, and taken off every position in double.

#include <cmath>
#include <limits>
#include <string>

#include <gtest/gtest.h>

#include "common/error.h"
#include "io/mesh/input_origin.h"

namespace {

using bm3d::detail::Error;
using bm3d::detail::InputOrigin;

const auto where = [] { return std::string("vertex 0 of a file"); };

// Places `first` and returns the origin it sets
InputOrigin originOf(double x, double y, double z) {
    InputOrigin origin;
    const double in[3] = {x, y, z};
    float out[3];
    origin.place(in, out, where);
    return origin;
}

TEST(InputOrigin, anAxisFromTenThousandOnHasTheFloorOfTheFirstCoordinateAsItsOrigin) {
    const InputOrigin origin = originOf(1200133.06, 8179735.03, 47.5);
    EXPECT_EQ(origin.axis(0), 1200133.0);
    EXPECT_EQ(origin.axis(1), 8179735.0);
    EXPECT_EQ(origin.axis(2), 0.0);
    EXPECT_FALSE(origin.isZero());
}

TEST(InputOrigin, theThresholdIsTenThousandAndTheFloorGoesDownForANegativeCoordinate) {
    EXPECT_EQ(originOf(10000, 0, 0).axis(0), 10000.0);
    EXPECT_EQ(originOf(9999.99, 0, 0).axis(0), 0.0);
    EXPECT_EQ(originOf(-10000, 0, 0).axis(0), -10000.0);
    EXPECT_EQ(originOf(-9999.99, 0, 0).axis(0), 0.0);
    EXPECT_EQ(originOf(-1200133.06, 0, 0).axis(0), -1200134.0);
    EXPECT_EQ(originOf(10000.99, 0, 0).axis(0), 10000.0);
}

TEST(InputOrigin, aModelNearZeroHasNoOriginAndIsStoredAsTheFloatsItIs) {
    InputOrigin origin;
    const double in[3] = {0.1, -9999.5, 123.456};
    float out[3];
    origin.place(in, out, where);
    EXPECT_TRUE(origin.isZero());
    for (int k = 0; k < 3; k++) {
        EXPECT_EQ(out[k], float(in[k]));
        EXPECT_FALSE(std::signbit(origin.axis(k)));
    }
}

TEST(InputOrigin, theOriginIsTakenOffInDoubleBeforeTheConversion) {
    InputOrigin origin = originOf(1200133.06, 8179735.03, 47.5);
    const double in[3] = {1200133.07, 8179735.04, 47.51};
    float out[3];
    origin.place(in, out, where);
    // 0.01 apart from the first, which a float of that size could not tell
    EXPECT_FLOAT_EQ(out[0], 0.07f);
    EXPECT_FLOAT_EQ(out[1], 0.04f);
    // an axis without an origin is the plain float of the coordinate
    EXPECT_EQ(out[2], float(47.51));
    // the first position is not special: a position before it is negative
    const double before[3] = {1200100.0, 8179700.0, 0.0};
    origin.place(before, out, where);
    EXPECT_FLOAT_EQ(out[0], -33.0f);
    EXPECT_FLOAT_EQ(out[1], -35.0f);
}

TEST(InputOrigin, onlyTheFirstPositionSetsTheOrigin) {
    InputOrigin origin = originOf(20000, 0, 0);
    const double in[3] = {50000, 30000, 30000};
    float out[3];
    origin.place(in, out, where);
    EXPECT_EQ(origin.axis(0), 20000.0);
    EXPECT_EQ(origin.axis(1), 0.0);
    EXPECT_EQ(origin.axis(2), 0.0);
    EXPECT_EQ(out[0], 30000.0f);
    EXPECT_EQ(out[1], 30000.0f);
}

// What a float cannot hold is refused as it was before there was an origin, and does not set one
TEST(InputOrigin, aPositionThatNoFloatHoldsIsRefusedAndSetsNoOrigin) {
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    const double positions[][3] = {{nan, 0, 0}, {0, inf, 0}, {0, 0, -inf}, {1e39, 0, 0}, {0, -1e39, 0}, {1e300, 1, 1}, {20000, 1e39, 0}};
    for (const auto& p : positions) {
        InputOrigin origin;
        float out[3];
        EXPECT_THROW(origin.place(p, out, where), Error) << p[0] << " " << p[1] << " " << p[2];
        EXPECT_TRUE(origin.isZero());
        // the next position is the first one
        const double next[3] = {30000, 0, 0};
        origin.place(next, out, where);
        EXPECT_EQ(origin.axis(0), 30000.0);
    }
}

TEST(InputOrigin, theMessageNamesTheVertexAndTheFile) {
    InputOrigin origin;
    const double in[3] = {1e39, 0, 0};
    float out[3];
    try {
        origin.place(in, out, where);
        FAIL();
    } catch (const Error& e) {
        EXPECT_NE(std::string(e.what()).find("vertex 0 of a file has a coordinate that is not a finite number"), std::string::npos)
            << e.what();
    }
}

// The largest float a position can be away from the origin: farther is stored as that, and the box of
// the model is refused for its size
TEST(InputOrigin, aPositionTooFarFromTheOriginForAFloatIsTheLargestFloat) {
    InputOrigin origin = originOf(3e38, 0, 0);
    const double in[3] = {-3e38, 0, 0};
    float out[3];
    origin.place(in, out, where);
    EXPECT_EQ(out[0], -std::numeric_limits<float>::max());
    EXPECT_TRUE(std::isfinite(out[0]));
}

TEST(InputOrigin, aHugeFirstCoordinateThatAFloatHoldsIsTheOriginOfItsAxis) {
    for (const double c : {1e30, -1e30, 3.4e38, -3.4e38}) {
        const InputOrigin origin = originOf(c, 0, 0);
        EXPECT_EQ(origin.axis(0), std::floor(c)) << c;
        EXPECT_TRUE(std::isfinite(origin.axis(0)));
    }
}

}  // namespace
