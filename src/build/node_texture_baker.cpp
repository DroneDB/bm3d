// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#include "node_texture_baker.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <utility>

#include "rect_packing.h"
#include "repeat_runs.h"
#include "tmesh.h"
#include "texel_blanking.h"
#include "../common/error.h"

namespace bm3d::detail {

namespace {

//The node error of a simplified node counts at most this many squared texels along a triangle
//edge: a texture finer than that does not make the node more precise than its triangles, which
//are about to be simplified.
const float MAX_SQUARED_TEXELS_PER_EDGE = 10.0f;

class UnionFind {
public:
	std::vector<int> parents;
	void init(int size) {
		parents.resize(size);
		for(int i = 0; i < size; i++)
			parents[i] = i;
	}

	int root(int p) {
		while(p != parents[p])
			p = parents[p] = parents[parents[p]];
		return p;
	}
	void link(int p0, int p1) {
		int r0 = root(p0);
		int r1 = root(p1);
		parents[r1] = r0;
	}
	int compact(std::vector<int> &node_component) { //change numbering of the connected components, return number
		node_component.resize(parents.size());
		std::map<int, int> remap;// inser root here and order them.
		for(size_t i = 0; i < parents.size(); i++) {
			int root = i;
			while(root != parents[root])
				root = parents[root];
			parents[i] = root;
			node_component[i] = remap.emplace(root, remap.size()).first->second;
		}
		return remap.size();
	}
};

//The pieces of texture a node uses: the connected pieces of its triangles that use one texture.
//Each has the box its texture coordinates span.
struct Charts {
	std::vector<vcg::Box2f> boxes;
	std::vector<int> texture;      //the texture each chart belongs to
	std::vector<int> ofVertex;     //the chart of each vertex of the mesh, -1 for none
	//the charts whose triangles all have their texture coordinates on one point or on one line: they
	//use the texture as a colour picker (CAD exports do), and read the texels under that point or line
	std::vector<bool> flat;
};

//Where each chart is cut from its texture, and the box it takes. The sampler of a model wraps (the
//texture repeats), so a chart is first moved by whole repeats of its texture to start in the unit
//square: that shows the same texels. A chart then inside the unit square is cut from the texels of
//the level. A chart that runs over an edge of its texture is cut from the texture repeated as a tile,
//at most maxWrappedSide texels on a side: the repeat is made smaller when the chart spans more.
struct ChartRects {
	std::vector<vcg::Point2i> sizes;
	std::vector<vcg::Point2i> origins;
	//the whole repeats each chart is moved by: subtracted from its texture coordinates
	std::vector<vcg::Point2f> shifts;
	//the side in texels of one repeat of the texture in the chart: the size of the level, or less for
	//a chart that repeats the texture over more texels than a chart may have
	std::vector<vcg::Point2i> periods;
	std::vector<bool> wrapped;
};

//The longest side of a chart that repeats its texture, in texels, before the packing has to make it
//smaller: a floor that repeats a texture of 1024 texels 50 times would otherwise need a node texture
//of 51200 texels, which does not pack
const int MAX_WRAPPED_CHART_SIDE = 4096;
//The packing halves that side until the charts fit, and until the charts that repeat their texture
//take no more texels than a node texture holds (the texture is made smaller to that size at the end,
//and the texels of a repeat beyond it would only be thrown away, after being drawn and packed), down to this
const int MIN_WRAPPED_CHART_SIDE = 64;

//The faces of a textured model that have no texture (a material with a colour and no map_Kd) are drawn
//with a node texture too: they read a square of white texels, which shows the colour of their vertices
//as it is. It is as large as keeps white texels at its middle through the downscaling of the node
//texture and the first mipmaps a viewer filters with. Without it they read whatever texel lies at
//(0, 0), a different colour in each node, which tinted them and drew the borders between nodes.
const int PLAIN_CHART_SIDE = 16;

//The texels of the stored node texture that a flat chart (see Charts::flat) has of its own colour on
//each side. Such a chart is cut as the texels it reads (one or two across, see chartRects); without a
//gutter the grey that the canvas is filled with lies next to it, which the blanking keeps that close to
//a triangle: the downscaling to the stored size averaged the chart with it, and lossy WebP stores the
//colour at half the resolution and decodes a texel from the next colour sample too, so the chart lost
//about half its chroma (orange came out grey-mauve). The gutter covers the colour sample of the chart's
//texels and the next one (two texels), the texel more that a viewer's bilinear filter reads, and the
//texel at the edge of the gutter that the downscaling averages with what lies beyond. That is the margin
//the blanking keeps around a triangle, so that the texels that far from the chart's triangles are its
//own colour, and a wider gutter would be blanked.
const int FLAT_CHART_GUTTER = TEXEL_MARGIN;

//Where each chart goes in the node texture: the corner of its rectangle, and the texels of its own
//colour packed around it on each side (its gutter, see chartGutter)
struct Packing {
	std::vector<vcg::Point2i> mapping;
	std::vector<int> gutters;
	vcg::Point2i finalSize;
};

} //namespace

NodeTextureBaker::NodeTextureBaker(const Settings &settings, const Logger &logger):
	maxNodeTextureSide_(settings.maxNodeTextureSide), logger_(logger), profile_(settings.profile) {
	atlas_.profile = settings.profile;
	atlas_.executor = settings.executor;
	atlas_.budget = settings.budget;
	atlas_.scale = simplifiedScale(settings.scaling);
	atlas_.cache_max = settings.maxMemory;
	//the texture tiles that do not fit in memory are kept next to the other caches
	atlas_.storage_prefix = settings.scratchPrefix;
}

bool NodeTextureBaker::addTextures(std::vector<LoadTexture> &textures, WorkProgress *progress) {
	if(textures.size()) {
		bool success = atlas_.addTextures(textures, progress);
		if(!success)
			return false;
	}
	return true;
}

void NodeTextureBaker::beginLevel(int level, float textureScale) {
	atlas_.buildLevel(level, textureScale);
	if(level > 0)
		atlas_.flush(level-1);
}

void NodeTextureBaker::endLevel() {
	atlas_.checkSpills();
}

//The levels a model needs before its texture is no finer than its triangles: each of these
//levels keeps a quarter of the texels (half the side), and a triangle whose edges span
//sqrt(MAX_SQUARED_TEXELS_PER_EDGE) texels covers about sqrt(3)/4 of their square. Until then the
//levels keep the triangles and only make the texture coarser: simplifying a node cut small to
//keep its texture within maxNodeTextureSide would collapse its inside onto a few vertices, its
//border being locked.
int NodeTextureBaker::textureOnlyLevels(double texelsPerTriangle, float scaling) {
	if(scaling <= 0 || scaling >= 1)
		return 0;
	const double balanced = std::sqrt(3.0) / 4.0 * MAX_SQUARED_TEXELS_PER_EDGE;
	const double density = texelsPerTriangle;
	if(density <= balanced)
		return 0;
	//a texture cannot be halved more than 64 times (2^64 texels along a side), and the density of a
	//model whose texture coordinates are huge is an infinity, or too large to count the levels of.
	//The levels are counted by multiplying by 4, which is exact, and not with log(density)/log(4):
	//the logarithm of the mathematical library is not the same in the last bit on every platform,
	//and a density that is a power of 4 times the balanced one would round up on some.
	const int kMaxLevels = 64;
	int levels = 0;
	for(double reached = balanced; reached < density && levels < kMaxLevels; reached *= 4)
		levels++;
	return levels;
}

namespace {

//Whether the texture coordinates of a triangle are on one point or on one line: it is no higher than a
//millionth of the texture (more for coordinates far from the unit square, whose floats are coarser)
//over its longest edge. The coordinates are subtracted in double, where the difference of two floats
//is exact.
bool hasNoTextureArea(const UvTriangle &triangle) {
	const vcg::Point2f &a = triangle[0], &b = triangle[1], &c = triangle[2];
	const double abx = double(b[0]) - double(a[0]), aby = double(b[1]) - double(a[1]);
	const double acx = double(c[0]) - double(a[0]), acy = double(c[1]) - double(a[1]);
	const double bcx = double(c[0]) - double(b[0]), bcy = double(c[1]) - double(b[1]);
	const double cross = abx * acy - aby * acx;
	const double longest = std::max({abx * abx + aby * aby, acx * acx + acy * acy, bcx * bcx + bcy * bcy});
	double reach = 1.0;
	for(const vcg::Point2f &p: triangle)
		reach = std::max({reach, std::abs(double(p[0])), std::abs(double(p[1]))});
	const double height = 1e-6 * reach;
	//cross / sqrt(longest) is the height over the longest edge
	return cross * cross <= height * height * longest;
}

//Finds the charts of the mesh. A chart's box leaves out the vertices at (0, 0), which stand for no
//coordinate.
Charts findCharts(TMesh &mesh, const Logger &logger) {
	Charts charts;
	std::vector<int> vertex_to_tex(mesh.vert.size(), -1);
	std::vector<int> &vertex_to_box = charts.ofVertex;

	//find connected pieces of triangles belonging to the same texture
	//iterate over the triangles and connect the vertices.
	UnionFind components;
	components.init(mesh.vert.size());

	for(auto &face: mesh.face) {
		int v[3];
		for(int i = 0; i < 3; i++) {
			v[i] = face.V(i) - &*mesh.vert.begin();

			int &t = vertex_to_tex[v[i]];

			if(t != -1 && t != face.tex) warn(logger, "Missing vertex replication across seams");
			t = face.tex;
		}
		components.link(v[0], v[1]);
		components.link(v[0], v[2]);
		assert(components.root(v[1]) == components.root(v[2]));
	}
	int n_boxes = components.compact(vertex_to_box);

	//assign a texture to each vertex (we already split)
	for(auto &face: mesh.face) {
		for(int i = 0; i < 3; i++) {
			int v = face.V(i) - &*mesh.vert.begin();
			vertex_to_tex[v] = face.tex;
		}
	}

	//assign all boxes to a tex (and remove boxes where the tex is -1

	//compute boxes
	std::vector<vcg::Box2f> &boxes = charts.boxes;
	std::vector<int> &box_texture = charts.texture;
	boxes.resize(n_boxes);
	box_texture.resize(n_boxes, -1);
	for(size_t i = 0; i < mesh.vert.size(); i++) {
		int b = vertex_to_box[i];
		int tex = vertex_to_tex[i];
		if(tex < 0) continue; //vertex not assigned.

		vcg::Box2f &box = boxes[b];
		box_texture[b] = tex;
		const auto &t = mesh.vert[i].T().P();
		if(t[0] != 0.0f || t[1] != 0.0f)
			box.Add(t);
	}

	//a chart is flat until one of its triangles has texture area
	std::vector<bool> &flat = charts.flat;
	flat.assign(n_boxes, true);
	for(auto &face: mesh.face) {
		if(face.IsD()) continue;
		const int b = vertex_to_box[face.V(0) - &*mesh.vert.begin()];
		if(flat[b] && !hasNoTextureArea({face.V(0)->T().P(), face.V(1)->T().P(), face.V(2)->T().P()}))
			flat[b] = false;
	}

	//erase boxes assigned to no texture, and remap vertex_to_box
	int count = 0;
	std::vector<int> remap(n_boxes, -1);
	for(int i = 0; i < n_boxes; i++) {
		if(box_texture[i] == -1)
			continue;
		boxes[count] = boxes[i];
		box_texture[count] = box_texture[i];
		flat[count] = flat[i];
		remap[i] = count++;
	}
	boxes.resize(count);
	box_texture.resize(count);
	flat.resize(count);
	for(int &b: vertex_to_box) {
		if(b >= 0 && b < n_boxes)
			b = remap[b];
		else
			b = -1;
	}
	return charts;
}

//How a chart is moved along one axis, from the span [low, high] of its texture coordinates there
//and the texels of its texture along it
struct SpanPlacement {
	float shift = 0;      //the whole repeats subtracted from the coordinates
	bool repeats = false; //the span, once moved, still runs over an edge of the texture
};

//The whole number of repeats that moves the span into [0, 1]: none when it is there already, and the
//one that starts it in [0, 1) when it is longer than one repeat or straddles an edge of the texture.
//A coordinate less than half a texel outside [0, 1] counts as on the edge: the simplified levels
//move the coordinates of an atlas a little past its edges, and that texel is the one it means.
//Moving each coordinate on its own (its fractional part) would instead cut the triangles that
//straddle an edge, and leave a negative coordinate outside.
SpanPlacement placeSpan(float low, float high, int texels) {
	const float tolerance = 0.5f / float(texels);
	if(low >= -tolerance && high <= 1.0f + tolerance)
		return SpanPlacement();
	const float fit = std::ceil(high - tolerance) - 1.0f;
	if(low - fit >= -tolerance)
		return {fit, false};
	return {std::floor(low), true};
}

//The weight below which a texel that a bilinear filter reads is left out of a flat chart: it changes a
//colour of 8 bits by less than one step. A coordinate meant to be on the centre of a texel is a float a
//little off it, and would otherwise bring the texel next to it.
const double NEGLIGIBLE_BILINEAR_WEIGHT = 1.0 / 256.0;

//The texels that a viewer's bilinear filter reads at the coordinates from low to high along one axis,
//in texels of the texture: the texel under a coordinate on the centre of a texel, the two whose centres
//are on either side of one that is not. first is the first of them and count how many there are; first
//may be outside the texture, which repeats.
void bilinearTexels(double low, double high, int &first, int &count) {
	first = int(std::floor(low - 0.5 + NEGLIGIBLE_BILINEAR_WEIGHT));
	const int last = int(std::ceil(high - 0.5 - NEGLIGIBLE_BILINEAR_WEIGHT));
	count = std::max(1, last - first + 1);
}

//The rectangle of texels that each chart is cut from. A chart with texture area is cut as its box with a
//texel more on every side, snapped outwards to whole texels. A flat chart (see Charts::flat) is cut as the
//texels a bilinear filter reads at its coordinates (see bilinearTexels), and no more: its gutter repeats
//the texels at the edge of its rectangle (see fillGutters), so that a texel more would put the colour of
//the next texel around it, which the downscaling and the colour samples of WebP then mix with the one it
//picks (a palette of swatches one texel wide). A chart inside the unit square is cut from the texels of
//`level` (the rectangle kept inside them); one that runs over an edge of its texture from the texture
//repeated (see ChartRects), at most maxWrappedSide texels on a side.
ChartRects chartRects(const Charts &charts, const TexAtlas &atlas, int level, int maxWrappedSide) {
	ChartRects rects;
	rects.sizes.resize(charts.boxes.size());
	rects.origins.resize(charts.boxes.size());
	rects.shifts.resize(charts.boxes.size(), vcg::Point2f(0.0f, 0.0f));
	rects.periods.resize(charts.boxes.size());
	rects.wrapped.resize(charts.boxes.size(), false);
	for(size_t b = 0; b < charts.boxes.size(); b++) {
		vcg::Box2f box = charts.boxes[b];
		int tex = charts.texture[b];
		if(tex < 0) continue;

		float w = atlas.width(tex, level); //img->size().width();
		float h = atlas.height(tex, level); //img->size().height();
		if(w <= 0 || h <= 0) continue;
		vcg::Point2i &size = rects.sizes[b];
		vcg::Point2i &origin = rects.origins[b];
		vcg::Point2i &period = rects.periods[b];
		period = vcg::Point2i(int(w), int(h));
		if(!box.IsNull()) {
			for(int k = 0; k < 2; k++) {
				const SpanPlacement placement = placeSpan(box.min[k], box.max[k], period[k]);
				rects.shifts[b][k] = placement.shift;
				rects.wrapped[b] = rects.wrapped[b] || placement.repeats;
			}
			box.min -= rects.shifts[b];
			box.max -= rects.shifts[b];
		}

		const bool flat = !box.IsNull() && charts.flat[b];
		if(rects.wrapped[b]) {
			for(int k = 0; k < 2; k++) {
				const double span = (double(box.max[k]) - double(box.min[k])) * period[k] + 2;
				if(span > maxWrappedSide)
					period[k] = std::max(1, int(period[k] * (maxWrappedSide - 2) / (span - 2)));
				if(flat) {
					bilinearTexels(double(box.min[k]) * period[k], double(box.max[k]) * period[k], origin[k], size[k]);
				} else {
					origin[k] = int(std::floor(double(box.min[k]) * period[k])) - 1;
					size[k] = int(std::ceil(double(box.max[k]) * period[k])) + 1 - origin[k];
				}
				//a repeat of one texel is the mean colour of the texture: the chart is that colour
				//however many repeats it spans, and its coordinates stop at the last texel
				if(period[k] == 1)
					size[k] = std::min(size[k], maxWrappedSide);
			}
			continue;
		}

		if(flat) {
			//inside the texture: a coordinate within half a texel of its edge reads the texel at the edge
			const int texels[2] = {int(w), int(h)};
			for(int k = 0; k < 2; k++) {
				int first = 0, count = 1;
				bilinearTexels(double(box.min[k]) * texels[k], double(box.max[k]) * texels[k], first, count);
				origin[k] = std::clamp(first, 0, texels[k] - 1);
				size[k] = std::clamp(first + count, origin[k] + 1, texels[k]) - origin[k];
			}
			continue;
		}

		float px = 1/(float)w;
		float py = 1/(float)h;
		box.Offset(vcg::Point2f(px, py));
		//snap to higher pix (clamped by 0 and 1 anyway)
		origin[0] = std::max(0.0f, std::floor(box.min[0]/px));
		origin[1] = std::max(0.0f, std::floor(box.min[1]/py));
		if(origin[0] >= w) origin[0] = w-1;
		if(origin[1] >= h) origin[1] = h-1;

		assert(origin[0] >= 0);

		size[0] = std::min(w, std::ceil(box.max[0]/px)) - origin[0];
		size[1] = std::min(h, std::ceil(box.max[1]/py)) - origin[1];
		if(size[0] <= 0) size[0] = 1;
		if(size[1] <= 0) size[1] = 1;
	}
	return rects;
}

//Walks the rectangle (x, y, width, height) of a texture repeated in both directions, each repeat
//period[0] x period[1] texels, in pieces that each lie inside one repeat: visit(tx, ty, sx, sy, columns,
//rows) is told where a piece goes in the rectangle (tx, ty) and what it is in the repeat
template<class Visit>
void forEachRepeatedPiece(const vcg::Point2i &period, int x, int y, int width, int height, Visit visit) {
	auto wrap = [](int value, int side) { return ((value % side) + side) % side; };
	for(int ty = 0; ty < height;) {
		const int sy = wrap(y + ty, period[1]);
		const int rows = std::min(height - ty, period[1] - sy);
		for(int tx = 0; tx < width;) {
			const int sx = wrap(x + tx, period[0]);
			const int columns = std::min(width - tx, period[0] - sx);
			visit(tx, ty, sx, sy, columns, rows);
			tx += columns;
		}
		ty += rows;
	}
}

//A rectangle of a texture at the level of the node
struct TextureRect {
	int texture = -1;
	int x = 0, y = 0, width = 0, height = 0;
};

//How the texels of one chart are got, as chartRects placed it
struct ChartReads {
	enum class Kind {
		Rectangle, //the rectangle cut from the level
		Repeated,  //the texture repeated as a tile at its size
		Averaged   //the texture made smaller to the repeat of the chart, which is read once for the node
	};
	Kind kind = Kind::Rectangle;
	//Averaged: the whole texture is read when it is the first chart of the node to use this repeat,
	//and made smaller to the period of the chart; the other charts find it by its key
	bool readsWholeTexture = false;
	TextureRect wholeTexture;
	std::pair<int, std::pair<int, int>> repeatKey;
};

//How chart `chart` is read; `repeats` holds the smaller repeats that earlier charts of the node read
ChartReads planChartReads(const Charts &charts, const ChartRects &rects, size_t chart, const TexAtlas &atlas, int level,
                          std::set<std::pair<int, std::pair<int, int>>> &repeats) {
	ChartReads reads;
	if(!rects.wrapped[chart])
		return reads;
	const int source = charts.texture[chart];
	const vcg::Point2i &period = rects.periods[chart];
	const int w = atlas.width(source, level);
	const int h = atlas.height(source, level);
	if(period[0] == w && period[1] == h) {
		reads.kind = ChartReads::Kind::Repeated;
		return reads;
	}
	//the repeat made smaller: the whole texture, averaged down once for the charts of the node
	reads.kind = ChartReads::Kind::Averaged;
	reads.repeatKey = std::make_pair(source, std::make_pair(period[0], period[1]));
	reads.readsWholeTexture = repeats.insert(reads.repeatKey).second;
	reads.wholeTexture = {source, 0, 0, w, h};
	return reads;
}

//The texels of the charts that repeat their texture
int64_t wrappedTexels(const ChartRects &rects) {
	int64_t texels = 0;
	for(size_t b = 0; b < rects.sizes.size(); b++)
		if(rects.wrapped[b])
			texels += int64_t(rects.sizes[b][0]) * int64_t(rects.sizes[b][1]);
	return texels;
}

//The side of the first square the rectangles of a node are packed in. The packing fills it from the left
//(see packRectangles): many small charts are packed as wide as it is, whatever the side of the node texture.
const int SMALLEST_PACKING_SIDE = 1096;

//Packs the rectangles in one image, in a square of SMALLEST_PACKING_SIDE texels on a side or, if they do
//not fit, in one twice as large, up to four times. False when they do not fit in the largest.
bool packRects(const std::vector<vcg::Point2i> &sizes, Packing &packing) {
	vcg::Point2i maxSize(SMALLEST_PACKING_SIDE, SMALLEST_PACKING_SIDE);
	for(int i = 0; i < 5; i++, maxSize[0]*= 2, maxSize[1]*= 2) {
		if(sizes.size() == 0) { //no texture!
			packing.finalSize = vcg::Point2i(1, 1);
			return true;
		}
		bool too_large = false;
		for(auto s: sizes) {
			if(s[0] >= maxSize[0] || s[1] >= maxSize[1])
				too_large = true;
		}
		if(too_large) {
			continue;
		}
		if(packRectangles(sizes, maxSize, packing.mapping, packing.finalSize))
			return true;
	}
	return false;
}

//The size the node texture is stored at: the packed rectangles, made smaller to fit in
//maxNodeTextureSide when it is set
vcg::Point2i storedSizeOf(const vcg::Point2i &finalSize, int maxNodeTextureSide) {
	vcg::Point2i storedSize = finalSize;
	const int packedSide = std::max(finalSize[0], finalSize[1]);
	if(maxNodeTextureSide > 0 && packedSide > maxNodeTextureSide) {
		const double ratio = double(maxNodeTextureSide) / double(packedSide);
		storedSize[0] = std::max(1, int(std::lround(finalSize[0] * ratio)));
		storedSize[1] = std::max(1, int(std::lround(finalSize[1] * ratio)));
	}
	return storedSize;
}

//How many texels of the packed texture make one of the stored texture, along the axis that is made
//the smallest
double downscaleOf(const vcg::Point2i &finalSize, int maxNodeTextureSide) {
	const vcg::Point2i storedSize = storedSizeOf(finalSize, maxNodeTextureSide);
	return std::max({1.0, double(finalSize[0]) / double(storedSize[0]), double(finalSize[1]) / double(storedSize[1])});
}

//The gutter of a chart: the texels of its own colour packed on each side of it, in the packed
//texture that is made `downscale` times smaller to be stored. A flat chart has FLAT_CHART_GUTTER
//texels of the stored texture. A chart with texture area has none, and is packed as it always was:
//its triangles read texels inside its rectangle, which is cut a texel wider than they reach.
int chartGutter(bool flat, double downscale) {
	return flat ? int(std::ceil(FLAT_CHART_GUTTER * downscale)) : 0;
}

//The most times the charts are packed with the gutters that the previous packing asks for
const int MAX_GUTTER_PACKINGS = 4;

//How many times more texels than the largest of a stored node texture, the first square of the packing
//and the charts without gutters a packing with gutters may take. The gutters of many flat charts (a point
//chart of 1 texel is packed as 9 x 9 texels, and as more when the node texture is made smaller) could make
//the packing grow at each repacking, to a canvas of gigabytes, and still not have its gutters.
const int MAX_GUTTER_GROWTH = 4;

//Packs the charts with their gutters, and the white square of the faces without a texture after them
//when plainChart. The gutters depend on how much the packed texture is made smaller, which they make
//larger: the charts are packed again with the gutters that a packing asks for, up to MAX_GUTTER_PACKINGS
//times, and the first packing whose gutters are as large as it asks for is kept. When the texture is
//made smaller to maxNodeTextureSide, the repacking stops when the gutters alone would take more texels of
//the stored texture than it has, and when a packing is larger than MAX_GUTTER_GROWTH allows. Without a
//packing that has its gutters (or when they do not fit), the charts are packed without gutters, as before
//there were any. A node without flat charts is packed once, with no gutter. The mapping is the corner of
//each chart, inside its gutter. False when the charts do not fit.
bool packCharts(const Charts &charts, const ChartRects &rects, bool plainChart, int maxNodeTextureSide, Packing &packing) {
	const size_t count = rects.sizes.size();
	const bool anyFlat = std::find(charts.flat.begin(), charts.flat.end(), true) != charts.flat.end();
	auto packWith = [&](const std::vector<int> &gutters, Packing &into) {
		std::vector<vcg::Point2i> sizes = rects.sizes;
		for(size_t b = 0; b < count; b++)
			sizes[b] += vcg::Point2i(2 * gutters[b], 2 * gutters[b]);
		if(plainChart)
			sizes.push_back(vcg::Point2i(PLAIN_CHART_SIDE, PLAIN_CHART_SIDE));
		if(!packRects(sizes, into))
			return false;
		into.gutters = gutters;
		return true;
	};
	auto guttersFor = [&](double downscale) {
		std::vector<int> gutters(count, 0);
		for(size_t b = 0; b < count; b++)
			gutters[b] = chartGutter(charts.flat[b], downscale);
		return gutters;
	};
	auto area = [](const vcg::Point2i &size) { return double(size[0]) * double(size[1]); };
	//the texels of the stored texture the gutters take, when the packing is made `downscale` times smaller
	auto storedGutterTexels = [&](const std::vector<int> &gutters, double downscale) {
		double texels = 0;
		for(size_t b = 0; b < count; b++)
			texels += area(rects.sizes[b] + vcg::Point2i(2 * gutters[b], 2 * gutters[b])) - area(rects.sizes[b]);
		return texels / (downscale * downscale);
	};
	const bool bounded = maxNodeTextureSide > 0;
	const double storedTexels = area(vcg::Point2i(maxNodeTextureSide, maxNodeTextureSide));
	double chartTexels = plainChart ? area(vcg::Point2i(PLAIN_CHART_SIDE, PLAIN_CHART_SIDE)) : 0.0;
	for(const vcg::Point2i &size: rects.sizes)
		chartTexels += area(size);
	const double largestPacking = MAX_GUTTER_GROWTH *
		std::max({storedTexels, area(vcg::Point2i(SMALLEST_PACKING_SIDE, SMALLEST_PACKING_SIDE)), chartTexels});

	bool packed = false;
	if(anyFlat) {
		double downscale = 1.0;
		std::vector<int> gutters = guttersFor(downscale);
		for(int attempt = 0; attempt < MAX_GUTTER_PACKINGS; attempt++) {
			if(bounded && storedGutterTexels(gutters, downscale) > storedTexels)
				break;
			Packing tried;
			if(!packWith(gutters, tried))
				break;
			if(bounded && area(tried.finalSize) > largestPacking)
				break;
			downscale = downscaleOf(tried.finalSize, maxNodeTextureSide);
			const std::vector<int> wanted = guttersFor(downscale);
			bool enough = true;
			for(size_t b = 0; b < count; b++)
				enough = enough && gutters[b] >= wanted[b];
			if(enough) {
				packing = std::move(tried);
				packed = true;
				break;
			}
			gutters = wanted;
		}
	}
	if(!packed && !packWith(std::vector<int>(count, 0), packing))
		return false;
	for(size_t b = 0; b < count && b < packing.mapping.size(); b++)
		packing.mapping[b] += vcg::Point2i(packing.gutters[b], packing.gutters[b]);
	return true;
}

//Gives each chart's gutter the colour of the chart's texels next to it: each texel of the gutter
//repeats the nearest texel of the chart
void fillGutters(Image &image, const ChartRects &rects, const Packing &packing) {
	for(size_t b = 0; b < rects.sizes.size() && b < packing.mapping.size(); b++) {
		const int gutter = packing.gutters[b];
		if(gutter <= 0)
			continue;
		const vcg::Point2i &corner = packing.mapping[b];
		const vcg::Point2i &size = rects.sizes[b];
		for(int y = corner[1] - gutter; y < corner[1] + size[1] + gutter; y++) {
			const uint32_t *from = image.scanLine(std::clamp(y, corner[1], corner[1] + size[1] - 1));
			uint32_t *to = image.scanLine(y);
			for(int x = corner[0] - gutter; x < corner[0] + size[0] + gutter; x++)
				to[x] = from[std::clamp(x, corner[0], corner[0] + size[0] - 1)];
		}
	}
}

//Points the texture coordinates of the mesh into the node texture, where each chart has been
//packed: the texel of the chart's repeat each coordinate falls on, from the corner of its rectangle.
//The vertices of no chart (those of the faces without a texture) point at the middle of the white
//square packed after the charts, when there is one, and at (0, 0) otherwise.
void remapTexCoords(TMesh &mesh, const Charts &charts, const ChartRects &rects, const Packing &packing,
                    const TexAtlas &atlas, int level, bool plainChart) {
	float pdx = 1/(float)packing.finalSize[0];
	float pdy = 1/(float)packing.finalSize[1];
	vcg::Point2f plain(0.0f, 0.0f);
	if(plainChart) {
		const vcg::Point2i &corner = packing.mapping[rects.sizes.size()];
		plain = vcg::Point2f((corner[0] + PLAIN_CHART_SIDE / 2.0f) * pdx, (corner[1] + PLAIN_CHART_SIDE / 2.0f) * pdy);
	}

	for(size_t i = 0; i < mesh.vert.size(); i++) {
		auto &p = mesh.vert[i];
		auto &uv = p.T().P();
		int b = charts.ofVertex[i];
		if(b == -1 || b >= (int)rects.origins.size() || b >= (int)packing.mapping.size() || b >= (int)charts.texture.size()) {
			uv = plain;
			continue;
		}
		const vcg::Point2i &o = rects.origins[b];
		vcg::Point2i m = packing.mapping[b];

		int tex = charts.texture[b];
		if(tex < 0) {
			uv = vcg::Point2f(0.0f, 0.0f);
			continue;
		}
		if(atlas.width(tex, level) <= 0 || atlas.height(tex, level) <= 0) {
			uv = vcg::Point2f(0.0f, 0.0f);
			continue;
		}
		const vcg::Point2i &period = rects.periods[b];
		float px = 1/(float)period[0];
		float py = 1/(float)period[1];

		uv -= rects.shifts[b];
		if(uv[0] < 0.0f)
			uv[0] = 0.0f;
		if(uv[1] < 0.0f)
			uv[1] = 0.0f;

		const vcg::Point2i &s = rects.sizes[b];
		float dx = std::min(uv[0]/px - o[0], float(s[0]));
		float dy = std::min(uv[1]/py - o[1], float(s[1]));
		if(dx < 0.0f) dx = 0.0f;
		if(dy < 0.0f) dy = 0.0f;

		uv[0] = (m[0] + dx)*pdx; //how many pixels from the origin
		uv[1] = (m[1] + dy)*pdy; //how many pixels from the origin

		assert(!std::isnan(uv[0]));
		assert(!std::isnan(uv[1]));
	}
}

//The error of the node, in the pixels of the texture as stored: the texture coordinates are
//relative to its size, so they need no change when it is made smaller, but a pixel covers more of
//the surface. Each axis counts the pixels of its own side.
void nodeError(TMesh &mesh, const vcg::Point2i &storedSize, bool simplified, NodeTexture &result) {
	const float storedWidth = float(storedSize[0]);
	const float storedHeight = float(storedSize[1]);
	float error = 0.0;
	float pixelXedge = 0.0f;
	for(auto &face: mesh.face) {
		for(int k = 0; k < 3; k++) {
			int j = (k==2)?0:k+1;

			float edge = vcg::SquaredNorm(face.P(k) - face.P(j));
			const vcg::Point2f uv = face.V(k)->T().P() - face.V(j)->T().P();
			float pixel = uv[0]*storedWidth*uv[0]*storedWidth + uv[1]*storedHeight*uv[1]*storedHeight;
			pixelXedge += pixel;
			//a node whose triangles are kept is as precise as its texels, however many there are
			if(simplified && pixel > MAX_SQUARED_TEXELS_PER_EDGE) pixel = MAX_SQUARED_TEXELS_PER_EDGE;
			if(pixel < 1)
				error += edge;
			else
				error += edge/pixel;
		}
	}
	pixelXedge = std::sqrt(pixelXedge/mesh.face.size()*3);
	//the mean over the edges of the squared size of a texel on the surface
	const float meanSquaredTexel = error/(3.0f*mesh.face.size());
	//A node whose triangles are kept is as precise as its texels. A simplified node keeps the
	//error the builder has always given it, three times that size (the sum was divided by the faces
	//and multiplied by 3, instead of divided by the edges): the error targets of the viewers are
	//set for it.
	result.error = (simplified ? 3.0f : 1.0f) * std::sqrt(meanSquaredTexel);
	result.pixelsPerEdge = pixelXedge;
}

} //namespace

namespace {

//A read of the pyramid: the part of a rectangle that is in one tile, and where it goes in what is drawn
//of it (the chart, or the whole texture that is made smaller for it), so many times from left to right and from the
//top down, a period of the chart apart. The reads are known before any texel is: a thread plans them, the
//thread that builds asks the cache for the tiles in that order, and a thread draws the charts from the tiles.
struct TextureReadStep {
	size_t entry = 0;  //the chart it is for, in TexturePlan::chartReads
	TextureRect from;
	int x = 0, y = 0;
	int columns = 1, rows = 1;
	bool last = false; //the last of the chart
};

//Adds the reads of the rectangle `from` that goes where `like` says, tile by tile in the order of the tiles, rows first
void addReadSteps(const TextureRect &from, const TextureReadStep &like, int tileSide, std::vector<TextureReadStep> &steps) {
	const auto endOf = [tileSide](int at, int end) { return std::min(end, (at / tileSide + 1) * tileSide); };
	for(int row = from.y; row < from.y + from.height;) {
		const int nextRow = endOf(row, from.y + from.height);
		for(int column = from.x; column < from.x + from.width;) {
			const int nextColumn = endOf(column, from.x + from.width);
			TextureReadStep step = like;
			step.from = {from.texture, column, row, nextColumn - column, nextRow - row};
			step.x = like.x + (column - from.x);
			step.y = like.y + (row - from.y);
			steps.push_back(step);
			column = nextColumn;
		}
		row = nextRow;
	}
}

//Adds the reads of a chart that repeats its texture at its size: the pieces of each repeat, row by row
void addRepeatSteps(int texture, const vcg::Point2i &period, const vcg::Point2i &origin, const vcg::Point2i &size, size_t entry,
                    int tileSide, std::vector<TextureReadStep> &steps) {
	const std::vector<RepeatRun> columns = repeatRuns(period[0], origin[0], size[0]);
	for(const RepeatRun &row: repeatRuns(period[1], origin[1], size[1])) {
		for(const RepeatRun &column: columns) {
			TextureReadStep like;
			like.entry = entry;
			like.x = column.start;
			like.y = row.start;
			like.columns = column.count;
			like.rows = row.count;
			addReadSteps({texture, column.source, row.source, column.length, row.length}, like, tileSide, steps);
		}
	}
}

uint64_t imageBytes(const vcg::Point2i &size) {
	return sampleBytes(uint64_t(std::max(0, size[0])), uint64_t(std::max(0, size[1])), sizeof(uint32_t));
}

} //namespace

//What is decided about the texture of a node before a texel of it is read: the charts, how each is
//cut and where it is packed, and what is read of the pyramid for them
struct TexturePlan {
	Charts charts;
	ChartRects rects;
	Packing packing;
	bool plainChart = false;
	int maxWrappedSide = 0;
	vcg::Point2i storedSize;
	int level = 0;
	bool simplified = false;
	//for each chart that has a texture, its reads
	std::vector<std::pair<size_t, ChartReads>> chartReads;
	//the reads of all of them, in order
	std::vector<TextureReadStep> steps;
	int tileSide = 0;
	//the node texture and the copy that is turned over, the textures that are made smaller for the charts
	//that repeat them, each whole and as it is made, and the reads
	uint64_t canvasBytes = 0;
};

std::shared_ptr<const TexturePlan> NodeTextureBaker::plan(TMesh &mesh, int level, bool simplified, const Logger &warnings) const {
	ProfileScope timed(profile_, ProfilePhase::TexturePlan);
	auto planned = std::make_shared<TexturePlan>();
	TexturePlan &plan = *planned;
	plan.level = level;
	plan.tileSide = atlas_.side;
	plan.simplified = simplified;
	plan.charts = findCharts(mesh, warnings);
	plan.plainChart = std::any_of(mesh.face.begin(), mesh.face.end(),
	                              [](const TFace &face) { return !face.IsD() && int(face.tex) < 0; });
	//the charts that repeat their texture are made smaller until they hold no more texels than a node
	//texture does and the node texture packs, or they are as small as they get: then they only have to pack
	const int64_t maxTexels = int64_t(maxNodeTextureSide_) * int64_t(maxNodeTextureSide_);
	int maxWrappedSide = MAX_WRAPPED_CHART_SIDE;
	for(;; maxWrappedSide /= 2) {
		plan.rects = chartRects(plan.charts, atlas_, level, maxWrappedSide);
		const bool smallest = maxWrappedSide / 2 < MIN_WRAPPED_CHART_SIDE;
		//no side limit (0) puts no limit on the texels; packing is not tried while the charts
		//are to be made smaller anyway
		if(!smallest && maxNodeTextureSide_ > 0 && wrappedTexels(plan.rects) > maxTexels)
			continue;
		if(packCharts(plan.charts, plan.rects, plan.plainChart, maxNodeTextureSide_, plan.packing))
			break;
		const bool repeats = std::find(plan.rects.wrapped.begin(), plan.rects.wrapped.end(), true) != plan.rects.wrapped.end();
		if(!repeats || smallest) {
			//an error, not a blank node texture: the texture coordinates of the node are not
			//remapped on this path, so its texture would be the size of the failed packing
			//(over 16K a side, gigabytes of memory) and its pixels unset.
			throw TexturePackingError("Failed packing: the texture in a single bm3d node would be > 16K\n"
			                          "Try to reduce the size of the nodes using -t (default is 4096)");
		}
	}
	plan.maxWrappedSide = maxWrappedSide;
	plan.storedSize = storedSizeOf(plan.packing.finalSize, maxNodeTextureSide_);

	std::set<std::pair<int, std::pair<int, int>>> repeats;
	for(int i = 0; i < (int)plan.charts.boxes.size(); i++) {
		if(plan.charts.texture[i] < 0) continue;
		plan.chartReads.emplace_back(size_t(i), planChartReads(plan.charts, plan.rects, size_t(i), atlas_, level, repeats));
	}

	uint64_t largestWhole = 0, smallerRepeats = 0;
	for(size_t entry = 0; entry < plan.chartReads.size(); entry++) {
		const ChartReads &reads = plan.chartReads[entry].second;
		const size_t first = plan.steps.size();
		const size_t chart = plan.chartReads[entry].first;
		const int texture = plan.charts.texture[chart];
		const vcg::Point2i &origin = plan.rects.origins[chart];
		const vcg::Point2i &size = plan.rects.sizes[chart];
		const vcg::Point2i &period = plan.rects.periods[chart];
		TextureReadStep like;
		like.entry = entry;
		if(reads.kind == ChartReads::Kind::Rectangle) {
			addReadSteps({texture, origin[0], origin[1], size[0], size[1]}, like, atlas_.side, plan.steps);
		} else if(reads.kind == ChartReads::Kind::Repeated) {
			addRepeatSteps(texture, period, origin, size, entry, atlas_.side, plan.steps);
		} else if(reads.readsWholeTexture) {
			addReadSteps(reads.wholeTexture, like, atlas_.side, plan.steps);
			largestWhole = std::max(largestWhole, imageBytes(vcg::Point2i(reads.wholeTexture.width, reads.wholeTexture.height)));
			smallerRepeats += imageBytes(period);
		}
		if(plan.steps.size() > first)
			plan.steps.back().last = true;
	}
	plan.canvasBytes = 2 * imageBytes(plan.packing.finalSize) + largestWhole + smallerRepeats +
	                   plan.steps.size() * sizeof(TextureReadStep);
	return planned;
}

//The node texture as it is drawn from the tiles it reads, which come in parts, in the order of the steps
//of its plan. One task at a time uses it.
class NodeCanvas {
public:
	explicit NodeCanvas(std::shared_ptr<const TexturePlan> plan): plan_(std::move(plan)) {}

	const TexturePlan &plan() const { return *plan_; }

	//Draws the next reads of the plan from their tiles, which are all done, and lets go of each tile as it is
	//drawn: the cache may have spilled it meanwhile
	void draw(std::vector<Tile> &tiles) {
		start();
		for(Tile &tile: tiles) {
			const TextureReadStep &step = plan_->steps[step_++];
			drawChartsBefore(step.entry);
			const auto &[chart, reads] = plan_->chartReads[step.entry];
			if(reads.kind == ChartReads::Kind::Averaged)
				drawWhole(reads, plan_->rects.periods[chart], step, tile.pixels.get());
			else if(chart < plan_->packing.mapping.size())
				drawRepeats(plan_->packing.mapping[chart], plan_->rects.periods[chart], step, tile.pixels.get());
			tile = Tile();
		}
	}

	//The texture with all its charts, when every read was drawn. The canvas keeps nothing of it.
	Image finish() {
		start();
		drawChartsBefore(plan_->chartReads.size());
		if(plan_->plainChart) {
			Image white(PLAIN_CHART_SIDE, PLAIN_CHART_SIDE);
			white.fill(Image::rgb(255, 255, 255));
			const vcg::Point2i &corner = plan_->packing.mapping[plan_->rects.sizes.size()];
			image_.draw(corner[0], corner[1], white);
		}
		fillGutters(image_, plan_->rects, plan_->packing);
		smallerRepeats_.clear();
		return std::move(image_);
	}

private:
	void start() {
		if(!image_.isNull())
			return;
		image_ = Image(plan_->packing.finalSize[0], plan_->packing.finalSize[1]);
		image_.fill(Image::rgb(127, 127, 127));
	}

	//Draws the part of the tile that the step reads at (x, y)
	void drawStep(Image &target, int x, int y, const TextureReadStep &step, const Image &tile) const {
		const int side = plan_->tileSide;
		target.draw(x, y, tile, step.from.x % side, step.from.y % side, step.from.width, step.from.height);
	}

	//Draws the part of the tile in a chart, as many times as the step says
	void drawRepeats(const vcg::Point2i &corner, const vcg::Point2i &period, const TextureReadStep &step, const Image &tile) {
		for(int row = 0; row < step.rows; row++)
			for(int column = 0; column < step.columns; column++)
				drawStep(image_, corner[0] + step.x + column * period[0], corner[1] + step.y + row * period[1], step, tile);
	}

	//Draws the part of the tile in the whole texture, which is made smaller with the last of them
	void drawWhole(const ChartReads &reads, const vcg::Point2i &period, const TextureReadStep &step, const Image &tile) {
		if(whole_.isNull())
			whole_ = Image(reads.wholeTexture.width, reads.wholeTexture.height);
		drawStep(whole_, step.x, step.y, step, tile);
		if(step.last) {
			smallerRepeats_.emplace(reads.repeatKey, whole_.downscaled(period[0], period[1]));
			whole_ = Image();
		}
	}

	//Draws the charts before `entry` that are made of a repeat that was read already; the others are drawn
	//by their reads
	void drawChartsBefore(size_t entry) {
		for(; entry_ < entry; entry_++) {
			const auto &[chart, reads] = plan_->chartReads[entry_];
			if(reads.kind != ChartReads::Kind::Averaged || chart >= plan_->packing.mapping.size())
				continue;
			const Image &repeat = smallerRepeats_.at(reads.repeatKey);
			const vcg::Point2i &corner = plan_->packing.mapping[chart];
			const vcg::Point2i &origin = plan_->rects.origins[chart];
			const vcg::Point2i &size = plan_->rects.sizes[chart];
			forEachRepeatedPiece(plan_->rects.periods[chart], origin[0], origin[1], size[0], size[1],
			                     [&](int tx, int ty, int sx, int sy, int columns, int rows) {
				image_.draw(corner[0] + tx, corner[1] + ty, repeat, sx, sy, columns, rows);
			});
		}
	}

	std::shared_ptr<const TexturePlan> plan_;
	size_t step_ = 0;
	size_t entry_ = 0;
	Image image_;
	Image whole_;
	std::map<std::pair<int, std::pair<int, int>>, Image> smallerRepeats_;
};

TextureDrawing NodeTextureBaker::draw(const std::shared_ptr<const TexturePlan> &plan) {
	OrderedExecutor &workers = atlas_.workers();
	ByteBudget &budget = atlas_.memory();
	TextureDrawing drawing;
	drawing.canvas = std::make_shared<NodeCanvas>(plan);
	drawing.hold = budget.reserve(plan->canvasBytes);
	const ByteBudget::Own ownCanvas(budget, plan->canvasBytes);

	const uint64_t partBytes = budget.limit() / uint64_t(workers.threads());
	const std::vector<TextureReadStep> &steps = plan->steps;
	for(size_t next = 0; next < steps.size();) {
		//the reads of this part, and the bytes of their tiles, each counted once, and of the list of them
		std::set<TexAtlas::Index> tiles;
		uint64_t bytes = 0;
		size_t end = next;
		for(; end < steps.size(); end++) {
			const TextureRect &from = steps[end].from;
			const TexAtlas::Index index = atlas_.tileIndex(from.texture, plan->level, from.x, from.y);
			const uint64_t more = sizeof(Tile) +
				(tiles.count(index) ? 0 : atlas_.tileBytes(from.texture, plan->level, from.x, from.y));
			if(end > next && (more > partBytes || bytes > partBytes - more))
				break;
			tiles.insert(index);
			bytes += more;
		}

		const ByteBudget::Hold hold = budget.reserve(bytes);
		const ByteBudget::Own ownPart(budget, bytes);
		std::vector<Tile> read;
		read.reserve(end - next);
		std::vector<TaskHandle> after = {drawing.drawn};
		{
			ProfileScope timed(profile_, ProfilePhase::TileReads);
			std::set<const void *> seen;
			TexAtlas::Index before(-1, -1, -1);
			for(; next < end; next++) {
				const TextureRect &from = steps[next].from;
				const TexAtlas::Index index = atlas_.tileIndex(from.texture, plan->level, from.x, from.y);
				//asking again for the tile that was asked for last changes nothing in the cache
				read.push_back(index == before ? read.back() : atlas_.getTile(index, hold));
				read.back().addTask(seen, after);
				before = index;
			}
		}
		drawing.drawn = workers.submit([canvas = drawing.canvas, read = std::move(read), hold, profile = profile_]() mutable {
			ProfileScope timed(profile, ProfilePhase::TileReads);
			canvas->draw(read);
			return true;
		}, after);
	}
	return drawing;
}

NodeTexture NodeTextureBaker::finish(TMesh &mesh, TextureDrawing &drawing) const {
	const TexturePlan &plan = drawing.canvas->plan();
	const ChartRects &rects = plan.rects;

	ProfileScope timed(profile_, ProfilePhase::TextureCompose);
	remapTexCoords(mesh, plan.charts, rects, plan.packing, atlas_, plan.level, plan.plainChart);

	NodeTexture result;
	nodeError(mesh, plan.storedSize, plan.simplified, result);
	result.wrappedTexels = wrappedTexels(rects);
	result.wrappedSideLimit = result.wrappedTexels > 0 ? plan.maxWrappedSide : 0;

	Image image = drawing.canvas->finish();
	image = image.mirrored().downscaled(plan.storedSize[0], plan.storedSize[1]);
	//the alpha of a cutout, averaged by the levels and by the downscaling, is cut at half: the node
	//texture is drawn or cut out, texel by texel
	image.binarizeAlpha();
	//the triangles of the flat charts read the texels along their edges
	std::vector<UvTriangle> triangles, lines;
	triangles.reserve(mesh.face.size());
	for(auto &face: mesh.face) {
		if(face.IsD()) continue;
		const int chart = plan.charts.ofVertex[face.V(0) - &*mesh.vert.begin()];
		const bool flat = chart >= 0 && chart < int(plan.charts.flat.size()) && plan.charts.flat[chart];
		(flat ? lines : triangles).push_back({face.V(0)->T().P(), face.V(1)->T().P(), face.V(2)->T().P()});
	}
	blankUndrawnTexels(image, triangles, lines);
	result.image = image;
	return result;
}

NodeTexture NodeTextureBaker::bake(TMesh &mesh, int level, bool simplified) {
	TextureDrawing drawing = draw(plan(mesh, level, simplified, logger_));
	atlas_.workers().wait(drawing.drawn);
	if(drawing.drawn.failed())
		std::rethrow_exception(drawing.drawn.error());
	return finish(mesh, drawing);
}

} //namespace
