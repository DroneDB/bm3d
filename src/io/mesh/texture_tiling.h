// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef BM3D_TEXTURE_TILING_H
#define BM3D_TEXTURE_TILING_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "trianglesoup.h"

//Which textures of a mesh are tiled: repeated over the surface, as a floor or a wall repeats one
//small picture. The triangles that use a texture cover its texture space (the unit square is one
//repeat) with a total area; a texture whose triangles cover more than MaxUntiledArea of it is tiled.
//A texture that is not tiled is drawn once, in a few repeats at most, so its texels are the
//texels of the model; a tiled one is drawn again and again with the same texels, which the node
//textures cannot hold at the resolution of the source.
class TextureTiling {
public:
	//a total area of exactly this is not tiled
	static constexpr double MaxUntiledArea = 4.0;

	//The area a triangle covers in texture space, half the cross product of its edges, in double
	//precision from the float coordinates. Not a number when a coordinate is not (infinite
	//coordinates give an infinite area, or not a number where two of them cancel).
	static double uvArea(const Triangle &t) {
		const double ax = double(t.vertices[1].t[0]) - double(t.vertices[0].t[0]);
		const double ay = double(t.vertices[1].t[1]) - double(t.vertices[0].t[1]);
		const double bx = double(t.vertices[2].t[0]) - double(t.vertices[0].t[0]);
		const double by = double(t.vertices[2].t[1]) - double(t.vertices[0].t[1]);
		return std::fabs(ax * by - bx * ay) / 2.0;
	}

	//Starts the textures of one more file: `count` textures that follow the `first` already counted.
	//The triangles of a file name their textures by index, and the file does not promise the
	//index is one of its textures, so a triangle of any other is not counted: a texture number
	//out of range must not make this grow.
	void begin(size_t first, size_t count) {
		first_ = first;
		areas_.resize(first + count, 0.0);
	}

	//Adds the area of a triangle to its texture, in the order the triangles come. A triangle with no
	//texture, or whose area is not a number (a texture coordinate that is not), adds nothing: it has
	//no area, and one such triangle must not turn the total of the others into one that is not a
	//number. An infinite area (an infinite coordinate) is kept: no repeat count is larger.
	void add(const Triangle &t) {
		if(t.tex < 0 || size_t(t.tex) < first_ || size_t(t.tex) >= areas_.size())
			return;
		const double area = uvArea(t);
		if(std::isnan(area))
			return;
		areas_[size_t(t.tex)] += area;
	}

	bool tiled(size_t tex) const {
		return tex < areas_.size() && areas_[tex] > MaxUntiledArea;
	}

	void clear() {
		areas_.clear();
		first_ = 0;
	}

private:
	std::vector<double> areas_; //by the index of the texture in the stream
	size_t first_ = 0;
};

#endif // BM3D_TEXTURE_TILING_H
