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
#ifndef BM3D_KDTREE_H
#define BM3D_KDTREE_H

#include <cstdint>
#include <string>
#include <vcg/space/box3.h>
#include "partition.h"
#include "../io/mesh/meshloader.h"
#include <vector>

class Stream;
class StreamSoup;
class Mesh;
class TMesh;

class KDCell {
public:
	vcg::Box3f box;
	int split;           //splitting axis: 0, 1,
	float middle;
	int children[2];     //first and second child
	int block;             //bin where triangle are stored.
	//the texel weight of the triangles of this leaf, those of tiled textures apart from the rest
	//(see KDTreeSoup::pushTriangle)
	double untiledWeight = 0.0;
	double tiledWeight = 0.0;
	bool divisible = true; //false once a split of this leaf turned out not to divide it (see KDTree::split)

	KDCell(): split(-1), middle(0), block(-1) {
		children[0] = children[1] = -1;
	}
	bool isLeaf() { return children[0] < 0; }
	double weight() const { return untiledWeight + tiledWeight; }
	void addWeight(double w, bool tiled) { (tiled ? tiledWeight : untiledWeight) += w; }
};

class KDTree {
public:    
	vcg::Point3f axes[3];
	//where the plane that splits a leaf lies among its triangles (see findRealMiddle): set by
	//setAxesDiagonal and setAxesOrthogonal, the second of which the constructor calls
	float ratio;
	std::vector<KDCell> cells;
	std::vector<vcg::Box3f> block_boxes;      //bounding box associated to the blocks (leaf nodes)
	//the textures of the input, set by whoever builds the tree: loading a stream leaves them
	//alone, since the streams of the coarser levels carry none
	std::vector<LoadTexture> textures;
	//the texel area of the current level relative to the textures above: each level of the
	//texture pyramid has fewer texels than the one before
	double texelScale = 1.0;

	KDTree(float adapt = 0.333);
	virtual ~KDTree() {}

	void load(Stream *stream);
	virtual void setMaxMemory(uint64_t m) = 0;
	virtual void clear() = 0;

	void setAxes(vcg::Point3f &x, vcg::Point3f &y, vcg::Point3f &z);
	void setAxesDiagonal();
	void setAxesOrthogonal();

	int nLeaves() { return block_boxes.size(); }
	void lock(Mesh &mesh, int block);
	void lock(TMesh &mesh, int block);
	bool isInNode(uint32_t node, vcg::Point3f &p);
	static bool isIn(vcg::Point3f *axes, vcg::Box3f &box, vcg::Point3f &p); //check if point is in the box (using axes) semiopen box.

protected:
	float adaptive; //from 0 (not adaptive, to 1) fully adaptive.

	virtual uint64_t addBlock() = 0;
	virtual void loadElements(Stream *stream) = 0;
	virtual void findRealMiddle(KDCell &node)  = 0;
	virtual void splitNode(KDCell &node, KDCell &child0, KDCell &child1) = 0;

	//false, leaving the leaf as it is, when its box cannot be divided (see kdtree.cpp)
	bool split(int n);
	float findMiddle(KDCell &node);
	bool isIn(vcg::Box3f &box, vcg::Point3f &p); //check if point is in the box (using axes) semiopen box.
	vcg::Box3f computeBox(vcg::Box3f &b);
};

class KDTreeSoup: public VirtualTriangleSoup, public KDTree {
public:
	double current_weight = 0;
	double max_weight = 0;
	float texelWeight = 0.1;   //for computing max  weight per block
	//a leaf over max_weight is split down to this many triangles, below the usual floor of a
	//sixteenth of a block: the texels of a node all go in one texture, which must stay small
	//enough to load, however few triangles cover them
	static const uint32_t min_heavy_triangles = 32;
	//The most texels the tiled textures of a node can add to what it holds: the baker draws the
	//repeats of the node's charts in at most this many (the area of a node texture), however many
	//times the triangles repeat them. 0 puts no limit.
	double maxTiledTexels = 0;
	KDTreeSoup(const std::string &prefix, float adapt = 0.333): VirtualTriangleSoup(prefix), KDTree(adapt) {}
	void setMaxMemory(uint64_t m) { return VirtualTriangleSoup::setMaxMemory(m); }
	void setMaxWeight(uint32_t weight) { max_weight = double(weight); }
	void clear();
	void pushTriangle(Triangle &t);
	double weight(Triangle &t);
	//whether the texture of the triangle is tiled (a triangle with no texture, or one the tree
	//has no texture for, is not)
	bool isTiled(const Triangle &t) const;
	//the texels per triangle of the leaf that holds the median triangle, at the scale of the
	//current level; 0 without textures
	double medianTexelsPerTriangle();

protected:
	uint64_t addBlock() { return VirtualTriangleSoup::addBlock(); }
	void loadElements(Stream *stream);
	void findRealMiddle(KDCell &node);
	void splitNode(KDCell &node, KDCell &child0, KDCell &child1);
	static int assign(Triangle &t, uint32_t &mask, vcg::Point3f axis, float middle);
};


#endif // BM3D_KDTREE_H
