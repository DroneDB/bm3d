/*
Nexus

Copyright(C) 2012 - Federico Ponchio
ISTI - Italian National Research Council - Visual Computing Lab

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License (http://www.gnu.org/licenses/gpl.txt)
for more details.
*/
#include <algorithm>
#include "../common/error.h"

#include "kdtree.h"
#include "../io/mesh/meshstream.h"
#include "mesh.h"
#include "tmesh.h"

using namespace std;

KDTree::KDTree(float adapt): adaptive(adapt) {
	axes[0] = vcg::Point3f(1.0f, 0.0f, 0.0f);
	axes[1] = vcg::Point3f(0.0f, 1.0f, 0.0f);
	axes[2] = vcg::Point3f(0.0f, 0.0f, 1.0f);
	//the ratio of the split goes with the axes: a tree loaded before either setter is called
	//splits as the orthogonal one does, instead of at a ratio that was never set
	setAxesOrthogonal();
}

void KDTree::load(Stream *stream) {

	KDCell node;
	node.block = 0;
	//the node.box is relative to the axes
	node.box = computeBox(stream->box);

	//Enlarge box to avoid numerical instabilities. (sigh!)
	float offset = node.box.Diag()/100;
	node.box.Offset(vcg::Point3f(offset, offset, offset));

	node.block = addBlock();
	cells.push_back(node);

	loadElements(stream);

	for(uint32_t i = 0; i < cells.size(); i++) {
		if(cells[i].isLeaf()) {
			int block = cells[i].block;
			block_boxes[block] = cells[i].box;
		}
	}
}
void KDTree::setAxes(vcg::Point3f &x, vcg::Point3f &y, vcg::Point3f &z) {
	axes[0] = x;
	axes[1] = y;
	axes[2] = z;
}

void KDTree::setAxesDiagonal() {
	ratio = 0.3333;
}

void KDTree::setAxesOrthogonal() {
	ratio = 0.6666;
}

vcg::Box3f KDTree::computeBox(vcg::Box3f &b) {
	vcg::Box3f box;
	//add all corners
	for(unsigned int i = 0; i < 8; i++) {
		vcg::Point3f p;
		for(int k = 0; k < 3; k++) {
			if(i & (1<<k))
				p[k] = b.min[k];
			else
				p[k] = b.max[k];
		}

		volatile float d0 = p*axes[0];
		volatile float d1 = p*axes[1];
		volatile float d2 = p*axes[2];
		box.Add(vcg::Point3f(d0, d1, d2));
	}
	return box;
}


bool KDTree::isInNode(uint32_t node, vcg::Point3f &p) {
	vcg::Box3f &box = block_boxes[node];
	return isIn(box, p);
}



bool KDTree::isIn(vcg::Box3f &box, vcg::Point3f &p) {
	return isIn(axes, box, p);
}

bool KDTree::isIn(vcg::Point3f *axes, vcg::Box3f &box, vcg::Point3f &p) {
	for(int i = 0; i < 3; i++) {
		volatile float m = p * axes[i]; //needed to ensure repeatability of the computation
		if(m < box.min[i] || m >= box.max[i]) return false;
	}
	return true;

}//check if point is in the box (using axes) semiopen box.

//The error for a leaf that is full and cannot be split. Smaller nodes would not help: they would
//hold fewer of the elements that cannot be told apart.
static bm3d::detail::Error indivisibleLeaf(uint64_t capacity, const char *elements) {
	return bm3d::detail::Error("more than " + std::to_string(capacity) + " " + elements + " lie in a region of the model "
	                 "too small to divide (" + elements + " that coincide, or closer to each other than the "
	                 "precision of their coordinates): the model cannot be split into nodes");
}

bool KDTree::split(int32_t node_number) {
	KDCell &node = cells[node_number];

	findMiddle(node);

	//A plane that is not strictly inside the box (the box is as thin as the floats allow, around
	//triangles that lie in the same place) gives one child the box of its parent and every
	//element: splitting that child again would do the same, forever, adding a block to the
	//scratch file each time. Each split that can be made makes the box smaller, so splitting
	//ends either way.
	const float lowest = node.box.min[node.split];
	const float highest = node.box.max[node.split];
	if(!(node.middle > lowest && node.middle < highest)) {
		node.divisible = false;
		return false;
	}

	//create new nodes
	KDCell child0;
	KDCell child1;
	child0.block = node.block;
	child1.block = addBlock();
	node.block = -1;

	child0.box = child1.box = node.box;
	child0.box.max[node.split] = child1.box.min[node.split] = node.middle;

	splitNode(node, child0, child1);

	node.block = -1;
	node.children[0] = cells.size();
	node.children[1] = cells.size() + 1;

	cells.push_back(child0);
	cells.push_back(child1);
	return true;
}


/* To find the splitting plane we compute the obunding box of the points
   inside the patch (might be different from the node bounding box,
   pick the largest edge and pick the plane that leave half the points on one side */
/* this method would be effective only if triangles arrived at random OR
   triangles arrived at different scales (1 every 10000, then 1 every 1000 then 1 every 100 etc...) */


float KDTree::findMiddle(KDCell &node) {
	if(adaptive == 0.0f) {
		node.split = node.box.MaxDim();
		node.middle = node.box.Center()[node.split];
		return node.middle;
	}

	findRealMiddle(node);

	float min = node.box.min[node.split];
	float max = node.box.max[node.split];
	float interval = max - min;

	float side = node.middle - node.box.min[node.split];
	float ratio = side/interval;
	float min_ratio = (1 - adaptive)/2;
	float max_ratio = (1 - min_ratio);
	assert(min_ratio <= max_ratio);

	if(ratio < min_ratio) node.middle = min + min_ratio*interval;
	if(ratio > max_ratio) node.middle = min + max_ratio*interval;

	return node.middle;
}


void KDTree::lock(Mesh &mesh, int block) {
	vcg::Box3f box = block_boxes[block];
	for(uint32_t i = 0; i < mesh.face.size(); i++) {
		AFace &f = mesh.face[i];
		for(int k = 0; k < 3; k++) {
			if(!isIn(box, f.V(k)->P())) {
				f.ClearW();
				break;
			}
		}
	}
}

void KDTree::lock(TMesh &mesh, int block) {
	vcg::Box3f box = block_boxes[block];
	for(uint32_t i = 0; i < mesh.face.size(); i++) {
		TFace &f = mesh.face[i];
		for(int k = 0; k < 3; k++) {
			if(!isIn(box, f.V(k)->P())) {
				f.ClearW();
				break;
			}
		}
	}
}

//SOUP

void KDTreeSoup::loadElements(Stream *s) {
	StreamSoup *stream = dynamic_cast<StreamSoup *>(s);
	while(true) {
		Soup soup = stream->streamTriangles();
		if(soup.size() == 0) break;
		for(unsigned int i = 0; i < soup.size(); i++) {
			pushTriangle(soup[i]);
		}
	}
	block_boxes.resize(nBlocks());
}

void KDTreeSoup::clear() {
	VirtualTriangleSoup::clear();
	cells.clear();
	block_boxes.clear();
}

void KDTreeSoup::findRealMiddle(KDCell &node) {
	Soup soup = get(node.block);

	// Handle empty soup case - use node box center as fallback
	if(soup.size() == 0) {
		node.split = node.box.MaxDim();
		node.middle = node.box.Center()[node.split];
		return;
	}

	vcg::Box3f box;
	for(uint32_t i = 0; i < soup.size(); i++) {
		Triangle &triangle = soup[i];
		for(int k = 0; k < 3; k++) {
			vcg::Point3f p(triangle.vertices[k].v);
			/* computation must be repeatable
			  Google for What Every Computer Scientist Should Know About Floating-Point Arithmetic
			  and see
			  Pitfalls in Computations on Extended-Based Systems
			  and cry
			  */
			volatile float d0 = p*axes[0];
			volatile float d1 = p*axes[1];
			volatile float d2 = p*axes[2];
			box.Add(vcg::Point3f(d0, d1, d2));
		}
	}
	//find split axis
	node.split = box.MaxDim();

	vcg::Point3f &axis = axes[node.split];

	std::vector<float> tmp;
	tmp.resize(soup.size());
	//use first vertex of triangle for estimating splitting
	for(uint32_t i = 0; i < soup.size(); i++) {
		vcg::Point3f p(soup[i].vertices[0].v);
		tmp[i] = p*axis;
	}
	std::sort(tmp.begin(), tmp.end());
	//node.middle = tmp[soup.size()/2];
	node.middle = tmp[(int)(soup.size()*ratio)];
}

void KDTreeSoup::splitNode(KDCell &node, KDCell &child0, KDCell &child1) {

	Soup source = get(child0.block, true);
	Soup dest = get(child1.block, true);

	uint32_t n0 = 0;
	vcg::Point3f axis = axes[node.split];
	for(uint32_t i = 0; i < source.size(); i++) {
		Triangle &t = source[i];
		uint32_t mask = 0;
		for(int k = 0; k < 3; k ++) {
			vcg::Point3f p(t.vertices[k].v);
			if(isIn(node.box, p))
				mask |= (1<<k);
		}
		int c = 0;
		if(mask != 0)
			c = assign(t, mask, axis, node.middle);
		const double w = weight(t);
		const bool tiled = isTiled(t);
		if(c == 0) {
			child0.addWeight(w, tiled);
			source[n0++] = t;
		} else {
			child1.addWeight(w, tiled);
			dest.push_back(t);
		}
	}
	source.resize(n0);
//	if(source.size() == 0 || dest.size() == 0)
//		cerr <<  "Degenerate point cloud" << endl;
	drop(child0.block);
	drop(child1.block);
}

void KDTreeSoup::pushTriangle(Triangle &t) {
	/* MOVED TO SIMPLIFICATION AND STREAM, because of pointcloud
	//skip triangle if degenerate
	if(t.vertices[0] == t.vertices[1] || t.vertices[0] == t.vertices[2] || t.vertices[1] == t.vertices[2])
		return; */

	uint32_t mask = 0x7;   //all inside
	int32_t node_number = 0;
	do {
		KDCell &node = cells[node_number];
		if(node.isLeaf()) {

			double w = 0;
			if(textures.size() && texelWeight > 0)
				w = weight(t);
			uint32_t node_triangles = occupancy[node.block];
			bool too_large = node_triangles >=triangles_per_block;
			bool too_heavy = node.weight() > max_weight;
			//A tiled texture draws the same texels again and again, and the baker keeps the node
			//texture small however many repeats there are: its weight alone is no reason to cut a
			//leaf into pieces of a few triangles, as the texels of a texture drawn once are. A leaf
			//is cut that small only by the weight of the textures that are not tiled; the whole
			//weight cuts it down to the usual floor of a leaf.
			bool too_heavy_untiled = node.untiledWeight > max_weight;
			bool too_small = node_triangles < (too_heavy_untiled ? min_heavy_triangles : triangles_per_block/16);
			//a leaf that cannot be divided takes triangles as long as it has room for them
			if(too_small || (!too_large && (!too_heavy || !node.divisible))) {
				Soup soup = get(node.block);
				soup.push_back(t);
				node.addWeight(w, isTiled(t));
				break;
			}
			if(!node.divisible)
				throw indivisibleLeaf(triangles_per_block, "triangles");
			//no space, add 1 block, split node and continue
			//reference to node might not be valid anymore.
			split(node_number);
		} else {
			int c = assign(t, mask, axes[node.split], node.middle);
			node_number = node.children[c];
		}
	} while(1);
}
double KDTreeSoup::weight(Triangle &t) {
	if(textures.size() == 0)
		return 0;

	if(t.tex < 0 || size_t(t.tex) >= textures.size())
		return 0;

	Vertex &v0 = t.vertices[0];
	Vertex &v1 = t.vertices[1];
	Vertex &v2 = t.vertices[2];

	double w = double(textures[t.tex].width);
	double h = double(textures[t.tex].height);
	double area = fabs(((v1.t[0] - v0.t[0])*(v2.t[1] - v0.t[1]) - (v2.t[0] - v0.t[0])*(v1.t[1] - v0.t[1])))/2.0;
	//compute area in texture space;
	return area*w*h*texelScale*texelWeight;
}

bool KDTreeSoup::isTiled(const Triangle &t) const {
	return t.tex >= 0 && size_t(t.tex) < textures.size() && textures[size_t(t.tex)].tiled;
}

double KDTreeSoup::medianTexelsPerTriangle() {
	if(textures.empty() || texelWeight <= 0)
		return 0;
	std::vector<std::pair<double, uint32_t>> leaves; //texels per triangle, triangles
	uint64_t triangles = 0;
	for(KDCell &cell: cells) {
		if(!cell.isLeaf() || cell.block < 0)
			continue;
		const uint32_t count = occupancy[cell.block];
		if(count == 0)
			continue;
		//The repeats of a tiled texture are not all texels of the leaf: the baker draws them in the
		//texture of the node at a size that texture holds, whatever the repeat count. Counted in
		//full they would put the median density of a model of repeated textures at millions of
		//texels for each triangle, and many levels of the model would only make a texture coarser;
		//they count at most the texels of one node texture.
		double texels = cell.untiledWeight / texelWeight;
		const double tiledTexels = cell.tiledWeight / texelWeight;
		texels += maxTiledTexels > 0 ? std::min(tiledTexels, maxTiledTexels) : tiledTexels;
		leaves.emplace_back(texels / count, count);
		triangles += count;
	}
	std::sort(leaves.begin(), leaves.end());
	uint64_t seen = 0;
	for(auto &leaf: leaves) {
		seen += leaf.second;
		if(2*seen >= triangles)
			return leaf.first;
	}
	return 0;
}

int KDTreeSoup::assign(Triangle &t, uint32_t &mask, vcg::Point3f axis, float middle) {
	int count[] = { 0, 1, 1, 2, 1, 2, 2, 3 };
	uint32_t mask0 = 0; //vertices ending up into child0
	uint32_t mask1 = 0; //vertices ending up into child1
	assert(mask != 0);
	for(int i = 0; i < 3; i++) {
		if(!(mask & (1<<i))) continue;    //vertex was already outside
		vcg::Point3f p(t.vertices[i].v);
		volatile float r = p*axis; //volatile for repeatability
		if(r >= middle)                   //careful, we have semiopen boxes
			mask1 |= (1<<i);
		else
			mask0 |= (1<<i);
	}
	assert(mask0 + mask1 > 0);
	if(count[mask1] >= count[mask0]) {
		mask = mask1;
		return 1;
	} else {
		mask = mask0;
		return 0;
	}
}
