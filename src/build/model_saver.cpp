// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#include "model_saver.h"

#include <memory>

#include "../common/error.h"
#include "../common/ordered_executor.h"
#include "../format/bm3d_writer.h"

namespace bm3d::detail {

namespace {

//A node as the file has it: its record, its patches and the bytes corto wrote for it
struct CompressedNode {
	NodeRecord record;
	std::vector<PatchRecord> patches;
	std::vector<unsigned char> stream;
};

//Compresses the node `index` from the bytes of its chunk. The counts and the ends of the patches are the
//encoder's: it dropped the degenerate triangles.
CompressedNode compressNode(const NodeCompressor &compressor, const Node &node, uint32_t index,
                            const std::vector<unsigned char> &chunk, std::vector<PatchRecord> &nodePatches,
                            const std::vector<uint32_t> &patchEnds) {
	const EncodedNode encoded = compressor.compress(chunk.data(), node.nvert, node.nface, patchEnds);

	CompressedNode done;
	done.record.error = node.error;
	done.record.vertexCount = encoded.vertexCount;
	done.record.faceCount = encoded.faceCount;
	for(int k = 0; k < 4; k++)
		done.record.cone[k] = node.cone.n[k];
	for(int k = 0; k < 3; k++)
		done.record.sphere.center[k] = node.sphere.Center()[k];
	done.record.sphere.radius = node.sphere.Radius();
	done.record.tightRadius = node.tight_radius;

	if(nodePatches.size() != encoded.groupEnds.size())
		throw Error("the encoder of node " + std::to_string(index) + " returned " + std::to_string(encoded.groupEnds.size()) +
		            " groups for " + std::to_string(nodePatches.size()) + " patches");
	for(size_t p = 0; p < nodePatches.size(); p++)
		nodePatches[p].triangleOffset = encoded.groupEnds[p];
	done.patches = std::move(nodePatches);
	done.stream = encoded.stream;
	return done;
}

} //namespace

void ModelSaver::save(ModelDag &dag, NodeTextureStore &textures, const std::string &filename, const std::string &metadata,
                      WorkProgress *progress) const {
	std::vector<Node> &nodes = dag.nodes();
	std::vector<PatchRecord> &patches = dag.patches();

	//find roots and adjust error
	const uint32_t nodeCount = nodes.size();
	const uint32_t sink = nodeCount - 1;
	const uint32_t nroots = countRoots(nodeCount,
		[&](uint32_t n) { return nodes[n].first_patch; },
		[&](uint32_t p) { return patches[p].node; });
	for(uint32_t j = 0; j < nroots; j++)
		nodes[j].error = nodes[j].tight_radius;

	vcg::Sphere3f modelSphere = emptySphere();
	for(uint32_t i = 0; i < nroots; i++)
		modelSphere.Add(nodes[i].tightSphere());

	//The step of the coordinates comes from the errors of the root and of the leaves. The error of a
	//root was just replaced by its radius: when the root is also a leaf (a model of a single node) its
	//error says nothing of how fine its triangles are, and a step of a twentieth of the radius was the
	//length of an edge of a sphere of 5000 triangles, so that the silhouette was jagged. The leaf that is
	//a root keeps the precision of the input instead: its step follows the length of its short edges
	//(the leaves of a larger model have an error that comes from the length of their edges).
	std::vector<float> leafErrors;
	for(uint32_t i = 0; i < sink; i++)
		if(patches[nodes[i].first_patch].node == sink)
			leafErrors.push_back(i < nroots ? nodes[i].shortEdge : nodes[i].error);
	const float step = coordinateStep(compression_.errorQ, nodes[0].error, leafErrors);
	//held by the tasks too: a save that fails leaves some of them running while the function is left
	const auto compressor = std::make_shared<const NodeCompressor>(dag.layout(), compression_, coordinateExponent(step));

	Bm3dWriter writer(filename, dag.layout(), {sink, static_cast<uint32_t>(patches.size()), static_cast<uint32_t>(textures.count())});

	if(progress)
		progress->expect(uint64_t(sink) + textures.count());

	//A texture is read back from the store, one at a time, and written where the writer is
	std::vector<unsigned char> image;
	const auto writeTexture = [&](uint32_t texture) {
		textures.read(texture, image);
		writer.addTexture(texture, image.data(), image.size());
		if(progress)
			progress->advance(1);
	};

	//NODES: compressed on the threads, written in the order of the graph, each followed by its texture. The
	//patches of a node name one texture. A texture that several nodes use follows the first of them in the file.
	OrderedExecutor &executor = workers_.executor;
	OrderedResults<CompressedNode> compressed(executor, [&](const CompressedNode &done) {
		writer.addNode(done.record, done.patches.data(), done.patches.size(), done.stream.data(), done.stream.size());
		if(progress)
			progress->advance(1);
		const uint32_t texture = done.patches[0].texture;
		if(texture != kNoTexture && !writer.hasTexture(texture))
			writeTexture(texture);
	});
	const size_t window = executor.workerCount() == 0 ? 1 : size_t(2 * executor.threads() + 2);
	for(uint32_t i = 0; i < sink; i++) {
		while(compressed.pending() >= window)
			compressed.commitOne();
		const Node &node = nodes[i];
		std::vector<uint32_t> patchEnds;
		for(uint32_t p = node.first_patch; p < nodes[i + 1].first_patch; p++)
			patchEnds.push_back(patches[p].triangleOffset);

		//A chunk of the graph is mapped until the next one is asked for, so the thread that compresses
		//the node is given a copy of it
		const size_t chunkBytes = size_t(dag.chunks().chunkSize(node.chunk));
		const unsigned char *memory = dag.chunks().getChunk(node.chunk);
		std::vector<unsigned char> chunk(memory, memory + chunkBytes);
		std::vector<PatchRecord> nodePatches(patches.begin() + node.first_patch, patches.begin() + nodes[i + 1].first_patch);
		const ByteBudget::Hold hold = workers_.budget.reserve(2 * uint64_t(chunkBytes));
		compressed.push(executor.submit([compressor, node, i, hold, chunk = std::move(chunk), nodePatches = std::move(nodePatches),
		                                 patchEnds = std::move(patchEnds)]() mutable {
			return compressNode(*compressor, node, i, chunk, nodePatches, patchEnds);
		}));
		compressed.commitReady();
	}
	compressed.commitAll();

	//the textures that no node uses, after the nodes, in texture order
	for(uint32_t texture = 0; texture < textures.count(); texture++)
		if(!writer.hasTexture(texture))
			writeTexture(texture);

	SphereRecord sphere;
	for(int k = 0; k < 3; k++)
		sphere.center[k] = modelSphere.Center()[k];
	sphere.radius = modelSphere.Radius();
	writer.finish(sphere, metadata);
}

} //namespace
