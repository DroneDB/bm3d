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

#include <vcg/space/rect_packer.h>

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

//Where each chart goes in the node texture
struct Packing {
	std::vector<vcg::Point2i> mapping;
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

	//erase boxes assigned to no texture, and remap vertex_to_box
	int count = 0;
	std::vector<int> remap(n_boxes, -1);
	for(int i = 0; i < n_boxes; i++) {
		if(box_texture[i] == -1)
			continue;
		boxes[count] = boxes[i];
		box_texture[count] = box_texture[i];
		remap[i] = count++;
	}
	boxes.resize(count);
	box_texture.resize(count);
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

//The rectangle of texels that each chart is cut from: its box with a texel more on every side,
//snapped outwards to whole texels. A chart inside the unit square is cut from the texels of `level`
//(the rectangle kept inside them); one that runs over an edge of its texture from the texture repeated
//(see ChartRects), at most maxWrappedSide texels on a side.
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

		if(rects.wrapped[b]) {
			for(int k = 0; k < 2; k++) {
				const double span = (double(box.max[k]) - double(box.min[k])) * period[k] + 2;
				if(span > maxWrappedSide)
					period[k] = std::max(1, int(period[k] * (maxWrappedSide - 2) / (span - 2)));
				origin[k] = int(std::floor(double(box.min[k]) * period[k])) - 1;
				size[k] = int(std::ceil(double(box.max[k]) * period[k])) + 1 - origin[k];
				//a repeat of one texel is the mean colour of the texture: the chart is that colour
				//however many repeats it spans, and its coordinates stop at the last texel
				if(period[k] == 1)
					size[k] = std::min(size[k], maxWrappedSide);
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

//How the texels of one chart are got, as chartRects placed it: the rectangles it reads of the
//texture in the order it reads them, and where they go in the chart. The reads are known before any
//texel is: a thread plans them, the thread that builds asks the cache for the tiles in that order,
//and a thread draws the chart from the tiles.
struct ChartReads {
	//the texels of the rectangle cut from the level
	enum class Kind {
		Rectangle, //one read, the chart
		Repeated,  //the texture repeated as a tile at its size: a read for each piece of each repeat
		Averaged   //the texture made smaller to the repeat of the chart, which is read once for the node
	};
	struct Piece {
		TextureRect from; //of the texture (Rectangle and Repeated) or of its smaller repeat (Averaged)
		int x = 0, y = 0; //where it goes in the chart
	};
	Kind kind = Kind::Rectangle;
	int width = 0, height = 0;
	std::vector<Piece> pieces;
	//Averaged: the whole texture is read when it is the first chart of the node to use this repeat,
	//and made smaller to `period`, whose key the other charts find it by
	bool readsWholeTexture = false;
	TextureRect wholeTexture;
	vcg::Point2i period;
	std::pair<int, std::pair<int, int>> repeatKey;
};

//The reads of chart `chart`; `repeats` holds the smaller repeats that earlier charts of the node read
ChartReads planChartReads(const Charts &charts, const ChartRects &rects, size_t chart, const TexAtlas &atlas, int level,
                          std::set<std::pair<int, std::pair<int, int>>> &repeats) {
	ChartReads reads;
	const int source = charts.texture[chart];
	const vcg::Point2i &o = rects.origins[chart];
	const vcg::Point2i &s = rects.sizes[chart];
	reads.width = s[0];
	reads.height = s[1];
	if(!rects.wrapped[chart]) {
		reads.pieces.push_back({{source, o[0], o[1], s[0], s[1]}, 0, 0});
		return reads;
	}

	const vcg::Point2i &period = rects.periods[chart];
	const int w = atlas.width(source, level);
	const int h = atlas.height(source, level);
	if(period[0] == w && period[1] == h) {
		reads.kind = ChartReads::Kind::Repeated;
		forEachRepeatedPiece(period, o[0], o[1], s[0], s[1], [&](int tx, int ty, int sx, int sy, int columns, int rows) {
			reads.pieces.push_back({{source, sx, sy, columns, rows}, tx, ty});
		});
		return reads;
	}
	//the repeat made smaller: the whole texture, averaged down once for the charts of the node
	reads.kind = ChartReads::Kind::Averaged;
	reads.period = period;
	reads.repeatKey = std::make_pair(source, std::make_pair(period[0], period[1]));
	reads.readsWholeTexture = repeats.insert(reads.repeatKey).second;
	reads.wholeTexture = {source, 0, 0, w, h};
	forEachRepeatedPiece(period, o[0], o[1], s[0], s[1], [&](int tx, int ty, int sx, int sy, int columns, int rows) {
		reads.pieces.push_back({{source, sx, sy, columns, rows}, tx, ty});
	});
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

//Packs the rectangles in one image, in a square of 1096 texels on a side or, if they do not fit, in
//one twice as large, up to four times. False when they do not fit in the largest.
bool packRects(const std::vector<vcg::Point2i> &sizes, Packing &packing) {
	vcg::Point2i maxSize(1096, 1096);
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
		if(too_large) { //TODO the packer should simply return false
			continue;
		}
		packing.mapping.clear(); //TODO this should be done inside the packer
		if(vcg::RectPacker<float>::PackInt(sizes, maxSize, packing.mapping, packing.finalSize))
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
};

std::shared_ptr<const TexturePlan> NodeTextureBaker::plan(TMesh &mesh, int level, bool simplified, const Logger &warnings) const {
	ProfileScope timed(profile_, ProfilePhase::TexturePlan);
	auto planned = std::make_shared<TexturePlan>();
	TexturePlan &plan = *planned;
	plan.level = level;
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
		std::vector<vcg::Point2i> sizes = plan.rects.sizes;
		if(plan.plainChart)
			sizes.push_back(vcg::Point2i(PLAIN_CHART_SIDE, PLAIN_CHART_SIDE));
		if(packRects(sizes, plan.packing))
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
	return planned;
}

TextureTiles NodeTextureBaker::touch(const TexturePlan &plan) {
	ProfileScope timed(profile_, ProfilePhase::TileReads);
	TextureTiles tiles;
	const auto ask = [&](const TextureRect &rect) {
		tiles.reads.push_back(atlas_.plan(rect.texture, plan.level, rect.x, rect.y, rect.width, rect.height));
	};
	for(const auto &entry: plan.chartReads) {
		const ChartReads &reads = entry.second;
		if(reads.kind == ChartReads::Kind::Averaged) {
			if(reads.readsWholeTexture)
				ask(reads.wholeTexture);
			continue;
		}
		for(const ChartReads::Piece &piece: reads.pieces)
			ask(piece.from);
	}

	//the tasks that make the tiles, and the memory the tiles take as long as the reads hold them
	std::set<const void *> seen;
	uint64_t largestRead = 0;
	for(const TileRead &read: tiles.reads) {
		largestRead = std::max(largestRead, uint64_t(4) * read.width * read.height);
		for(const TileUse &use: read.uses) {
			if(!seen.insert(use.tile.pixels.identity()).second)
				continue;
			tiles.pinnedBytes += use.tile.bytes();
			if(!use.tile.pixels.isDone())
				tiles.tasks.push_back(use.tile.pixels);
		}
	}
	//the node texture and the copy that is turned over, and the largest rectangle with the one it is made of
	const uint64_t canvas = uint64_t(4) * plan.packing.finalSize[0] * plan.packing.finalSize[1];
	tiles.workingBytes = tiles.pinnedBytes + 2 * canvas + 2 * largestRead;
	return tiles;
}

void NodeTextureBaker::waitFor(const TextureTiles &tiles) {
	atlas_.workers().waitAll(tiles.tasks);
}

NodeTexture NodeTextureBaker::compose(TMesh &mesh, const TexturePlan &plan, TextureTiles &tiles) const {
	const Charts &charts = plan.charts;
	const ChartRects &rects = plan.rects;
	const Packing &packing = plan.packing;

	std::unique_ptr<ProfileScope> timed(new ProfileScope(profile_, ProfilePhase::TextureCompose));
	Image image(packing.finalSize[0], packing.finalSize[1]);
	image.fill(Image::rgb(127, 127, 127));

	remapTexCoords(mesh, charts, rects, packing, atlas_, plan.level, plan.plainChart);

	NodeTexture result;
	nodeError(mesh, plan.storedSize, plan.simplified, result);
	result.wrappedTexels = wrappedTexels(rects);
	result.wrappedSideLimit = result.wrappedTexels > 0 ? plan.maxWrappedSide : 0;

	//copy the charts into the image using the mapping, each from the reads the plan made for it
	timed.reset(new ProfileScope(profile_, ProfilePhase::TileReads));
	std::map<std::pair<int, std::pair<int, int>>, Image> smallerRepeats;
	size_t next = 0;
	//the tiles of a read are let go of when it is drawn: the cache may have spilled them meanwhile
	const auto take = [&]() {
		TileRead &read = tiles.reads[next++];
		Image rect = read.compose();
		read.uses.clear();
		return rect;
	};
	for(const auto &entry: plan.chartReads) {
		const size_t chart = entry.first;
		const ChartReads &reads = entry.second;
		Image rect;
		if(reads.kind == ChartReads::Kind::Rectangle) {
			rect = take();
		} else {
			rect = Image(reads.width, reads.height);
			if(reads.kind == ChartReads::Kind::Repeated) {
				for(const ChartReads::Piece &piece: reads.pieces)
					rect.draw(piece.x, piece.y, take());
			} else {
				auto found = smallerRepeats.find(reads.repeatKey);
				if(reads.readsWholeTexture)
					found = smallerRepeats.emplace(reads.repeatKey, take().downscaled(reads.period[0], reads.period[1])).first;
				const Image &repeat = found->second;
				for(const ChartReads::Piece &piece: reads.pieces)
					rect.draw(piece.x, piece.y, repeat.copy(piece.from.x, piece.from.y, piece.from.width, piece.from.height));
			}
		}
		if(chart < packing.mapping.size())
			image.draw(packing.mapping[chart][0], packing.mapping[chart][1], rect);
	}
	timed.reset(new ProfileScope(profile_, ProfilePhase::TextureCompose));
	if(plan.plainChart) {
		Image white(PLAIN_CHART_SIDE, PLAIN_CHART_SIDE);
		white.fill(Image::rgb(255, 255, 255));
		const vcg::Point2i &corner = packing.mapping[rects.sizes.size()];
		image.draw(corner[0], corner[1], white);
	}

	image = image.mirrored().downscaled(plan.storedSize[0], plan.storedSize[1]);
	//the alpha of a cutout, averaged by the levels and by the downscaling, is cut at half: the node
	//texture is drawn or cut out, texel by texel
	image.binarizeAlpha();
	std::vector<UvTriangle> triangles;
	triangles.reserve(mesh.face.size());
	for(auto &face: mesh.face) {
		if(face.IsD()) continue;
		triangles.push_back({face.V(0)->T().P(), face.V(1)->T().P(), face.V(2)->T().P()});
	}
	blankUndrawnTexels(image, triangles);
	result.image = image;
	return result;
}

NodeTexture NodeTextureBaker::bake(TMesh &mesh, int level, bool simplified) {
	const std::shared_ptr<const TexturePlan> planned = plan(mesh, level, simplified, logger_);
	TextureTiles tiles = touch(*planned);
	waitFor(tiles);
	return compose(mesh, *planned, tiles);
}

} //namespace
