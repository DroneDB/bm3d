// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "input_reader.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <vector>

#include "../io/mesh/meshstream.h"

namespace bm3d::detail {

namespace {

//The builder computes in floats the squares of the lengths in a model and the products of its
//edges (the bounding sphere, the cone of the normals, the quadrics of the simplification), and
//those overflow when the model is some billions of units across (a city is 1e7 millimetres). The
//bounding sphere of a model beyond that is not a number and the search for it never ended: that
//is what a file of random bytes read as floats did.
const double kMaxModelSize = 1e9;

//How many bits of a float tell the positions of an interval apart: the bits of the mantissa that
//are left once the distance of the interval from 0 has taken its share. An interval far from 0
//(1200133 to 1200200, say) is a handful of floats.
float intervalPrecision(float a, float b) {
	const float max = std::max(std::fabs(a), std::fabs(b));
	if(max < 1)
		return 23;
	const float diff = std::fabs(b - a);
	if(diff < 1)
		return 23;
	return std::log2(diff) - std::log2(max) + 23;
}

//The same for an axis whose positions are relative to an origin, where an interval less than a unit
//wide is no reason to ask for nothing: it is far from 0 when the first vertex is away from the model,
//and has lost its positions then. The step of the floats is compared with the size of the model (the
//diagonal of its box), because an axis along which the model is flat needs few of them. A model
//with the first vertex on it is never refused: it is less than 2 from its origin on this axis, or at
//least a unit wide and no further from the origin than twice its size.
float relativePrecision(float a, float b, double size) {
	const float max = std::max(std::fabs(a), std::fabs(b));
	if(max < 2)
		return 23;
	return float(std::log2(size) - std::log2(double(max)) + 23);
}

//The least bits of the three intervals of the box, whose diagonal is `size`
float boxFloatPrecision(const vcg::Box3f &box, const InputOrigin &origin, double size) {
	float precision = 23;
	for(int k = 0; k < 3; k++)
		precision = std::min(precision, origin.axis(k) == 0 ? intervalPrecision(box.min[k], box.max[k])
		                                                    : relativePrecision(box.min[k], box.max[k], size));
	return precision;
}

//The fewest bits of the positions that the builder needs to tell the parts of a model apart
const float kMinPrecisionBits = 12;

//The positions are relative to the origin the loaders took from the first vertex (see InputOrigin).
//A model that is far from that point, or from 0 where the first vertex is near it, is a few floats
//wide whatever the origin is, and neither the kd-tree nor the simplification can work with it. The
//input is the cause: only the user can move the model.
const char *const kTooFar =
	"The model is too far from the first vertex of the file, or from the origin of its coordinates, "
	"for the positions to be told apart: the builder stores each position relative to the first "
	"vertex (rounded down to a whole number on each axis where it is 10000 or more from zero), and "
	"this model is far from it compared with its own size. The first vertex may be a stray one, "
	"away from the model. Move the model so that the first vertex of the file is on it, or so that "
	"its coordinates are near zero, and build again: ";

void requirePrecision(const StreamSoup &stream, double size, const std::string &input) {
	if(boxFloatPrecision(stream.box, stream.origin(), size) < kMinPrecisionBits)
		throw InputError(kTooFar + input);
}

//The loaders leave out the triangles whose vertices are the same: all of them, when the model is so
//far from the first vertex that its positions are one float
void requireTriangles(StreamSoup &stream, const std::string &input) {
	if(stream.size() != 0)
		return;
	if(stream.origin().isZero())
		throw InputError("The input holds no triangles: " + input);
	throw InputError("The input holds no triangles, or none is left of those it holds once their positions are stored. "
	                 "If it holds triangles: " + (kTooFar + input));
}

} //namespace

void readMesh(StreamSoup &stream, const std::string &input) {
	readingInput([&] {
		std::string mtl;  // not exposed yet
		stream.load(std::vector<std::string>{input}, mtl);
	});
	requireTriangles(stream, input);

	// in double, where the square of the largest float difference still fits
	double squared = 0;
	for(int k = 0; k < 3; k++) {
		const double extent = double(stream.box.max[k]) - double(stream.box.min[k]);
		squared += extent * extent;
	}
	const double size = std::sqrt(squared);
	if(!(size <= kMaxModelSize)) {
		std::ostringstream message;
		message << "The model is " << std::setprecision(3) << size << " units across (the diagonal of its "
		        << "bounding box); the largest that can be built is " << kMaxModelSize << ": " << input;
		throw InputError(message.str());
	}
	requirePrecision(stream, size, input);
}

} //namespace
