// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The origin of the positions of a model: three numbers, in input units, that the loaders subtract
// from every position they read. A projected model (a survey in UTM, say, whose first vertex is
// 1200133.06 8179735.03 47.5) has coordinates that a float cannot tell 0.01 apart: stored as read,
// its vertices fall on the same few floats, and the kd-tree refuses it as too far from the origin.
// Taken in double, relative to a whole number near the first vertex, the same positions fit a float
// with a precision of a millimetre. The position of the file plus the origin is the position of the
// input.

#ifndef BM3D_INPUT_ORIGIN_H
#define BM3D_INPUT_ORIGIN_H

#include <algorithm>
#include <cmath>
#include <limits>

#include "finite.h"

namespace bm3d::detail {

class InputOrigin {
public:
	//A coordinate of the first position that is this far from 0 (in either direction) is the
	//origin of its axis; a nearer one leaves the axis as it is. A model that has small
	//coordinates is not touched, so it is built to the byte as it always was.
	static constexpr double kShiftFrom = 10000;

	//The origin of an axis: the floor of the coordinate of the first position when it is far from
	//0, otherwise 0 (never -0). The origin is zero before a position is placed.
	double axis(int k) const { return origin_[k]; }
	bool isZero() const { return origin_[0] == 0 && origin_[1] == 0 && origin_[2] == 0; }

	//The position `in` of the input as the builder stores it, in out. The first position placed
	//sets the origin, so the loaders place the vertices in the order of the file. An axis whose
	//origin is 0 is the plain conversion to float, with no arithmetic; the others subtract the
	//origin in double, before the conversion. Throws Error, with where() as the place in the file
	//(see requireFinite), for a position that a float cannot hold, also when it is the first one:
	//the refusal does not depend on the origin. A position that is more than a float holds away
	//from the origin is stored as the largest float: the model is then larger than the builder
	//builds, and is refused for its size, as it was without an origin.
	template<class Where>
	void place(const double in[3], float out[3], const Where &where) {
		const float plain[3] = { float(in[0]), float(in[1]), float(in[2]) };
		requireFinite(plain, where);
		if(!set_)
			settle(in);
		for(int k = 0; k < 3; k++)
			out[k] = origin_[k] == 0 ? plain[k] : relative(in[k], origin_[k]);
	}

private:
	static float relative(double coordinate, double origin) {
		const double difference = coordinate - origin;
		constexpr double largest = std::numeric_limits<float>::max();
		return float(std::min(largest, std::max(-largest, difference)));
	}

	void settle(const double in[3]) {
		for(int k = 0; k < 3; k++)
			origin_[k] = std::fabs(in[k]) >= kShiftFrom ? std::floor(in[k]) : 0.0;
		set_ = true;
	}

	double origin_[3] = { 0, 0, 0 };
	bool set_ = false;
};

} //namespace

#endif // BM3D_INPUT_ORIGIN_H
