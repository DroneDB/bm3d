// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#include "level_builder.h"

#include <assert.h>
#include <string.h>
#include <algorithm>
#include <memory>

#include "kdtree.h"
#include "mesh.h"
#include "tmesh.h"
#include "../common/error.h"
#include "../io/mesh/meshstream.h"

namespace bm3d::detail {

namespace {

//the most vertices a node may have: a node indexes its vertices with 16 bits (at most 65535), and
//the builder has always stopped a little below that
const size_t MAX_NODE_VERTICES = 60000;

//The first nface triangles of the simplified mesh, those that are not deleted, which go to the
//stream the next level is made from once the node has its number in the graph
template<class SimplifiedMesh>
std::vector<Triangle> simplifiedTriangles(SimplifiedMesh &mesh, int nface) {
	std::vector<Triangle> triangles(size_t(std::max(nface, 0)));
	mesh.getTriangles(triangles.data(), 0);
	return triangles;
}

//A node whose vertices, split along its texture seams and colour borders, are more than a node
//holds is an error, not a node left out: skipping the block would leave a hole in the model, at this
//level and at every coarser one built from it. The build is made again with smaller nodes.
void requireNodeVertices(size_t vertices, int triangles, const char *splitAlong) {
	if(vertices > MAX_NODE_VERTICES)
		throw NodeTooLargeError("a node of " + std::to_string(triangles) + " triangles has " +
		                        std::to_string(vertices) + " vertices once it is split along its " + splitAlong +
		                        ", more than the " + std::to_string(MAX_NODE_VERTICES) + " a node holds");
}

//The warnings a node gives while its stages run on threads, which are told to the logger by the
//thread that commits the node, in the order of the nodes
struct NodeWarnings {
	std::vector<std::string> messages;
	Logger sink() {
		return [this](const std::string &message) { messages.push_back(message); };
	}
};

//A soup the mesh can load from a copy of the triangles of a block
struct SoupCopy {
	explicit SoupCopy(std::vector<Triangle> &triangles): size(uint32_t(triangles.size())), soup(triangles.data(), &size, size) {}
	SoupCopy(const SoupCopy &) = delete;
	SoupCopy &operator=(const SoupCopy &) = delete;
	uint32_t size;
	Soup soup;
};

} //namespace

//What the stages of a node make, which is put in the graph, the store and the stream when the node
//is committed
struct LevelBuilder::NodeProduct {
	int triangles = 0;                       //those of the node as it was cut from the input
	std::vector<unsigned char> serialized;
	Node node;
	float error = 0;
	std::vector<PatchRecord> patches;
	std::vector<Triangle> simplified;        //its simplified triangles, with no node yet
	bool textured = false;
	std::vector<unsigned char> texture;      //the node texture, encoded
};

//The mesh of a node that has a texture, as far as the first stage took it: the node split along its
//seams, which the texture is made for and the node is written from, and the mesh that is simplified
struct LevelBuilder::PlannedNode {
	TMesh mesh;
	TMesh split;
	int triangles = 0;
	bool keepTriangles = false;
	std::shared_ptr<const TexturePlan> plan;
};

//A node on its way: where it is, what its stages gave
struct LevelBuilder::Job {
	unsigned block = 0;
	bool empty = false;           //a cell with no triangle: there is no node
	std::shared_ptr<NodeWarnings> warnings = std::make_shared<NodeWarnings>();
	//a node with a texture is planned first, and made when the cache has given its tiles
	TaskResult<std::shared_ptr<PlannedNode>> planned;
	TaskResult<NodeProduct> product;
	//what went wrong before a task of the node ran, on the calling thread or in the planning
	std::exception_ptr failure;
};

struct LevelBuilder::Level {
	KDTreeSoup *input;
	StreamSoup *output;
	int level;
	bool keepTriangles;
};

LevelBuilder::LevelBuilder(ModelDag &dag, float scaling, NodeTextures *textures, BuildWorkers &workers,
                           const Logger &logger, ColorSource colors, WorkProgress *progress, BuildProfile *profile):
	dag_(dag), scaling_(scaling), textures_(textures), workers_(workers), logger_(logger), colors_(colors),
	progress_(progress), profile_(profile) {
}

void LevelBuilder::buildLevel(KDTreeSoup &input, StreamSoup &output, int level, float textureScale, bool keepTriangles) {
	if(textures_)
		textures_->baker.beginLevel(level, textureScale);

	const Level where{&input, &output, level, keepTriangles};
	OrderedExecutor &executor = workers_.executor;
	//the nodes between the first stage and the commit: as many as keep the threads busy
	const size_t window = executor.workerCount() == 0 ? 1 : size_t(2 * executor.threads() + 2);
	const unsigned blocks = unsigned(input.nBlocks());

	std::deque<Job> jobs;
	unsigned next = 0;
	size_t unasked = 0; //the index in jobs of the first node whose tiles the cache was not asked for
	bool starting = true; //no node after one that failed
	bool failed = false;
	const auto isDone = [](const Job &job) {
		return job.empty || job.failure || (job.product.isValid() && job.product.isDone());
	};
	const auto commitFront = [&]() {
		Job job = std::move(jobs.front());
		jobs.pop_front();
		if(unasked > 0)
			unasked--;
		commitNode(where, job);
	};

	for(;;) {
		//start nodes while the window is not full; none after a node failed
		while(starting && next < blocks && jobs.size() < window) {
			jobs.push_back(startNode(where, next++));
			starting = !jobs.back().failure;
		}
		if(jobs.empty())
			break;
		if(!failed && unasked < jobs.size()) {
			failed = !askForTiles(jobs[unasked++]);
			starting = starting && !failed;
			while(!jobs.empty() && unasked > 0 && isDone(jobs.front()))
				commitFront();
		} else {
			commitFront();
		}
	}
	if(textures_)
		textures_->baker.endLevel();
}

uint32_t LevelBuilder::storeChunk(const std::vector<unsigned char> &serialized) {
	VirtualChunks &chunks = dag_.chunks();
	const uint32_t chunk = chunks.addChunk(serialized.size());
	unsigned char *where = chunks.getChunk(chunk);
	memcpy(where, serialized.data(), serialized.size());
	chunks.dropChunk(chunk); //no neede anymore
	return chunk;
}

LevelBuilder::Job LevelBuilder::startNode(const Level &level, unsigned block) {
	Job job;
	job.block = block;
	try {
		startStages(level, job);
	} catch(...) {
		job.failure = std::current_exception();
	}
	return job;
}

void LevelBuilder::startStages(const Level &level, Job &job) {
	const unsigned block = job.block;
	probe(NodeStage::Start, block, job.warnings->sink());
	//The triangles of the cell are copied out of the kd-tree, which maps its blocks for one reader at a time
	std::vector<Triangle> triangles;
	{
		Soup soup = level.input->get(block);
		assert(soup.size() < (1<<16));
		if(soup.size() == 0) {
			job.empty = true;
			return;
		}
		triangles.assign(soup.elements, soup.elements + soup.size());
	}

	OrderedExecutor &executor = workers_.executor;
	const std::shared_ptr<NodeWarnings> warnings = job.warnings;
	if(!textures_) {
		KDTreeSoup *input = level.input;
		job.product = executor.submit([this, input, triangles = std::move(triangles), block, warnings]() mutable {
			return makePlainNode(*input, triangles, block, warnings->sink());
		});
		return;
	}
	KDTreeSoup *input = level.input;
	const int levelNumber = level.level;
	const bool keepTriangles = level.keepTriangles;
	job.planned = executor.submit([this, input, levelNumber, keepTriangles, triangles = std::move(triangles), block,
	                               warnings]() mutable {
		probe(NodeStage::Prepare, block, warnings->sink());
		const int count = int(triangles.size());
		auto planned = std::make_shared<PlannedNode>();
		{
			ProfileScope timed(profile_, ProfilePhase::NodePrepare);
			SoupCopy copy(triangles);
			planned->triangles = count;
			planned->keepTriangles = keepTriangles;
			planned->mesh.load(copy.soup, colors_);
			//no need to mutex the input, it won't change anything.
			input->lock(planned->mesh, int(block));
			//we need to replicate vertices where textured seams occours
			planned->split.copyFrom(planned->mesh);
			planned->split.splitSeams(dag_.layout());
			requireNodeVertices(planned->split.vert.size(), count, "texture seams and colour borders");
		}
		planned->plan = textures_->baker.plan(planned->split, levelNumber, !keepTriangles, warnings->sink());
		return planned;
	});
}

bool LevelBuilder::askForTiles(Job &job) {
	if(job.failure)
		return false;
	if(!job.planned.isValid())
		return true;
	OrderedExecutor &executor = workers_.executor;
	executor.wait(job.planned);
	if(job.planned.failed()) {
		job.failure = job.planned.error();
		return false;
	}
	const std::shared_ptr<PlannedNode> planned = job.planned.get();
	job.planned = TaskResult<std::shared_ptr<PlannedNode>>();
	try {
		//the cache is asked for the tiles of the node in the order of the nodes, which is what decides the
		//tiles that stay in memory and the tiles that are spilled
		TextureDrawing drawing = textures_->baker.draw(planned->plan);
		const TaskHandle drawn = drawing.drawn;
		const unsigned block = job.block;
		const std::shared_ptr<NodeWarnings> warnings = job.warnings;
		job.product = executor.submit([this, planned, drawing = std::move(drawing), block, warnings]() mutable {
			return composeTexturedNode(*planned, drawing, block, warnings->sink());
		}, {drawn});
	} catch(...) {
		job.failure = std::current_exception();
		return false;
	}
	return true;
}

LevelBuilder::NodeProduct LevelBuilder::makePlainNode(KDTreeSoup &input, std::vector<Triangle> &triangles, unsigned block,
                                                      const Logger &warnings) {
	probe(NodeStage::Prepare, block, warnings);
	SoupCopy copy(triangles);
	Mesh mesh;
	NodeProduct product;
	product.triangles = int(copy.size);
	{
		ProfileScope timed(profile_, ProfilePhase::NodePrepare);
		mesh.load(copy.soup, colors_);
	}
	ProfileScope timed(profile_, ProfilePhase::NodeGeometry);
	const int ntriangles = product.triangles;

	//no need to mutex the input, it won't change anything.
	input.lock(mesh, int(block));

	std::vector<PatchRecord> &patches = product.patches;
	mesh.preparePatches(dag_.layout(), patches);
	//the node is written from a copy whose vertices are split along the borders of the colours of
	//its faces; the mesh keeps one vertex per position, which the simplification needs
	Mesh split;
	Mesh *written = &mesh;
	if(dag_.layout().colors && mesh.hasColorSeams()) {
		split.copyFrom(mesh);
		split.splitColorSeams();
		requireNodeVertices(split.vert.size(), ntriangles, "colour borders");
		written = &split;
	}
	product.serialized.resize(written->serializedSize(dag_.layout()));
	written->serialize(product.serialized.data(), dag_.layout());

	product.node = written->getNode(); //get node data before simplification

	probe(NodeStage::Compose, block, warnings);
	mesh.lockVertices();
	mesh.quadricInit(); //needed only if Mesh::QUADRICS
	product.error = mesh.simplify(ntriangles*scaling_, Mesh::QUADRICS);
	product.simplified = simplifiedTriangles(mesh, mesh.fn);
	return product;
}

LevelBuilder::NodeProduct LevelBuilder::composeTexturedNode(PlannedNode &planned, TextureDrawing &drawing, unsigned block,
                                                            const Logger &warnings) {
	probe(NodeStage::Compose, block, warnings);
	NodeProduct product;
	product.textured = true;
	product.triangles = planned.triangles;
	TMesh &mesh = planned.mesh;
	TMesh &tmp = planned.split; //this is needed saving a mesh with vertices on seams duplicated., and for node tex coordinates to be rearranged

	const NodeTexture baked = textures_->baker.finish(tmp, drawing);
	//the memory of the canvas is for the next nodes: this one only has its texture from here
	drawing = TextureDrawing();
	if(baked.image.isNull())
		throw Error("could not create the texture of a node");

	{
		ProfileScope timed(profile_, ProfilePhase::NodeGeometry);
		//save node in the temporary structure
		product.serialized.resize(tmp.serializedSize(dag_.layout()));
		tmp.serialize(product.serialized.data(), dag_.layout(), product.patches);
		product.node = tmp.getNode();
		product.error = baked.error;

		//VICIUOS TRICK: we could save only a texture every 2 geometry levels since the patch is contained also to a parent node.
		//we could store the texture in the parent nodes i and have it good also for the children node.
		//but only starting from the bottom.
		int nvert = planned.triangles*scaling_;
		if(planned.keepTriangles)
			nvert = planned.triangles;
		else if(nvert < 64) //don't simplify too much!
			nvert = 64;
		mesh.simplify(nvert, TMesh::QUADRICS);
		product.simplified = simplifiedTriangles(mesh, mesh.fn);
	}
	{
		ProfileScope timed(profile_, ProfilePhase::TextureEncode);
		product.texture = textures_->encoder.encode(baked.image);
	}
	return product;
}

void LevelBuilder::commitNode(const Level &level, Job &job) {
	//what the node said before it failed, or that it did not, is told first
	const auto tellWarnings = [&]() {
		for(const std::string &message: job.warnings->messages)
			warn(logger_, message);
	};
	if(job.empty) {
		//the point where the work of a level is counted: a cell with no triangle has none
		if(progress_)
			progress_->advance(0);
		return;
	}
	if(job.failure) {
		tellWarnings();
		std::rethrow_exception(job.failure);
	}
	workers_.executor.wait(job.product);
	if(job.product.failed()) {
		tellWarnings();
		std::rethrow_exception(job.product.error());
	}
	tellWarnings();

	ProfileScope timed(profile_, ProfilePhase::NodeCommit);
	const NodeProduct &product = job.product.get();
	std::vector<PatchRecord> patches = product.patches;
	if(product.textured) {
		const size_t texture = textures_->store.reserve();
		for(PatchRecord &patch: patches)
			patch.texture = texture;
		textures_->store.store(texture, product.texture);
	}
	const uint32_t chunk = storeChunk(product.serialized);
	const uint32_t current = dag_.addNode(product.node, chunk, product.error, patches, NodeBox(level.input, job.block));
	for(Triangle triangle: product.simplified) {
		triangle.node = current;
		if(!triangle.isDegenerate())
			level.output->pushTriangle(triangle);
	}
	//the node is in the graph: the point where the work of a level is counted
	if(progress_)
		progress_->advance(uint64_t(product.triangles));
}

} //namespace
