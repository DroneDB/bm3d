// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#ifndef BM3D_LEVEL_BUILDER_H
#define BM3D_LEVEL_BUILDER_H

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

#include "build_workers.h"
#include "face_color.h"
#include "model_dag.h"
#include "node_texture_baker.h"
#include "node_texture_store.h"
#include "../common/build_profile.h"
#include "../common/logger.h"
#include "../common/ordered_executor.h"
#include "../common/work_progress.h"
#include "../io/image/image_encoder.h"

class KDTreeSoup;
class StreamSoup;
class Mesh;
class TMesh;

namespace bm3d::detail {

//What a level of a model with textures needs besides the graph: the maker of the texture of a node,
//where the textures are kept once they are made, and the encoder that makes each one a file. The
//three belong to whoever builds the model, which keeps them alive for the levels.
struct NodeTextures {
	NodeTextureBaker &baker;
	NodeTextureStore &store;
	const ImageEncoder &encoder;
};

//The stages of a node a test may stop at (see LevelBuilder::setStageProbe)
enum class NodeStage { Start, Prepare, Compose };

//Makes one level of the model. The cells of the kd-tree are the nodes of the level: each is
//serialized into a chunk of the graph (with the texture it is given, if the model has textures),
//added to the graph, and simplified; its simplified triangles go to the stream that the kd-tree
//of the next level is made from.
//
//The nodes are made in stages on the threads of the build (see BuildWorkers), and the stages that
//change what the next ones read run on the calling thread, in the order of the nodes, which is the
//order of the build with one thread: the triangles of a node are copied out of the kd-tree, the node is
//split along its seams and its texture planned (on a thread); the tiles of the texture are asked of
//the cache (calling thread) and drawn (on a thread); the node is serialized and simplified and the texture
//encoded (on a thread); and the node is put in the graph, the texture in the store and the triangles in
//the stream (calling thread). The file is the same with any number of threads.
class LevelBuilder {
public:
	//scaling: the share of the triangles of a node kept by the simplification, as the nodes of
	//the next level hold them. textures: null for a model without textures. colors: where the
	//colours of the model come from (see FaceColor). logger gets the warnings, on the calling thread
	//and in the order of the nodes that gave them.
	//progress, when not null, is told the triangles of each node as it is made (see WorkProgress)
	//profile, when not null, is told the time of the stages of a node (see BuildProfile)
	LevelBuilder(ModelDag &dag, float scaling, NodeTextures *textures, BuildWorkers &workers, const Logger &logger,
	             ColorSource colors = ColorSource::Vertices, WorkProgress *progress = nullptr,
	             BuildProfile *profile = nullptr);

	//Makes the nodes of `level` from the cells of `input` and streams their simplified triangles to
	//`output`. textureScale: the side of the textures of this level relative to the level below.
	//keepTriangles: the level keeps the triangles of the level below and only halves its textures,
	//for a model whose texture is much finer than its triangles. When a node fails, the nodes before it
	//are put in the graph and the failure of the first node that failed is thrown, with the warnings
	//the nodes up to it gave.
	void buildLevel(KDTreeSoup &input, StreamSoup &output, int level, float textureScale, bool keepTriangles);

	//For a test of the order of warnings and failures: called, on whichever thread runs it, at the start of
	//each stage of each node (Start on the calling thread, when its triangles are copied), with the cell of the node and where the warnings of the node go; what it
	//throws is the failure of the node at that stage
	using StageProbe = std::function<void(unsigned block, NodeStage stage, const Logger &warnings)>;
	void setStageProbe(const StageProbe &probe) { probe_ = probe; }

private:
	struct NodeProduct;
	struct PlannedNode;
	struct Job;
	struct Level;

	//A node on its way; what goes wrong on the calling thread is the node's failure
	Job startNode(const Level &level, unsigned block);
	void startStages(const Level &level, Job &job);
	std::shared_ptr<PlannedNode> prepareTexturedNode(const Level &level, std::vector<Triangle> &triangles, unsigned block, const Logger &warnings);
	NodeProduct composeTexturedNode(PlannedNode &planned, TextureDrawing &drawing, unsigned block, const Logger &warnings);
	NodeProduct makePlainNode(KDTreeSoup &input, std::vector<Triangle> &triangles, unsigned block, const Logger &warnings);
	//Asks the cache for the tiles of the texture of a node and starts the task that makes the node; false
	//when that fails, the failure being the node's
	bool askForTiles(Job &job);
	//Puts the node in the graph; throws what the node threw, after the warnings it gave
	void commitNode(const Level &level, Job &job);
	//moves the serialized node to a chunk of the graph and returns its index
	uint32_t storeChunk(const std::vector<unsigned char> &serialized);
	void probe(NodeStage stage, unsigned block, const Logger &warnings) const {
		if(probe_)
			probe_(block, stage, warnings);
	}

	ModelDag &dag_;
	float scaling_;
	NodeTextures *textures_;
	BuildWorkers &workers_;
	Logger logger_;
	ColorSource colors_;
	WorkProgress *progress_;
	BuildProfile *profile_;
	StageProbe probe_;
};

} //namespace

#endif // BM3D_LEVEL_BUILDER_H
