// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The saver puts the texture of each node right after the payload of the node, and the textures that
// no node uses after the last node, whatever the numbers of the textures are and whatever the number
// of threads that compress the nodes; a texture that cannot be written leaves no file.

#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "build/build_workers.h"
#include "build/dag_ops.h"
#include "build/model_dag.h"
#include "build/model_saver.h"
#include "build/node_texture_store.h"
#include "format/bm3d_reader.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using bm3dtest::pathToUtf8;

constexpr uint32_t kSinkWhileBuilding = 0;

std::vector<unsigned char> fakeImage(size_t length, unsigned char fill) {
    std::vector<unsigned char> image(length, fill);
    std::memcpy(image.data(), "RIFF", 4);
    std::memcpy(image.data() + 8, "WEBP", 4);
    return image;
}

// The vertices (positions, texture coordinates) and the triangles of a strip, in a chunk of the graph
uint32_t addStrip(ModelDag& dag, uint32_t triangles, float x) {
    const uint32_t vertices = triangles + 2;
    const size_t bytes = size_t(vertices) * 20 + size_t(triangles) * 6;
    const uint32_t chunk = uint32_t(dag.chunks().addChunk(bytes));
    unsigned char* memory = dag.chunks().getChunk(chunk);
    std::memset(memory, 0, size_t(dag.chunks().chunkSize(chunk)));
    float* positions = reinterpret_cast<float*>(memory);
    float* uvs = positions + 3 * size_t(vertices);
    for (uint32_t v = 0; v < vertices; v++) {
        const float at[3] = {x + float(v), float(v % 2), 0.0f};
        std::memcpy(positions + 3 * size_t(v), at, sizeof(at));
        uvs[2 * v] = float(v) / float(vertices);
        uvs[2 * v + 1] = float(v % 2);
    }
    uint16_t* faces = reinterpret_cast<uint16_t*>(uvs + 2 * size_t(vertices));
    for (uint32_t t = 0; t < triangles; t++) {
        faces[3 * t] = uint16_t(t);
        faces[3 * t + 1] = uint16_t(t + 1);
        faces[3 * t + 2] = uint16_t(t + 2);
    }
    return chunk;
}

// A root that refines to three leaves, and four textures. The textures a model names are numbered in the
// order the nodes were made, and the graph is turned round before it is saved, so that the numbers are not
// the order of the nodes in the file.
struct Model {
    bm3dtest::TempDir dir;
    ModelDag dag{[] { VertexLayout layout; layout.texCoords = true; return layout; }(), pathToUtf8(dir.file("chunks"))};
    NodeTextureStore store{pathToUtf8(dir.file("textures"))};
    std::vector<std::vector<unsigned char>> images;

    // `textureOf`: the texture of the root and of the three leaves, in the order they are made
    explicit Model(const std::vector<uint32_t>& textureOf, bool storeEveryTexture = true) {
        for (int t = 0; t < 4; t++) {
            images.push_back(fakeImage(30 + 11 * size_t(t), (unsigned char)(0x40 + t)));
            const size_t id = store.reserve();
            if (storeEveryTexture || t != 3)
                store.store(id, images.back());
        }
        const NodeBox box;
        uint32_t leaves[3];
        for (int i = 0; i < 3; i++) {
            Node node;
            node.sphere = vcg::Sphere3f(vcg::Point3f(10.0f * float(i), 0, 0), 4.0f);
            node.nvert = 3;
            node.nface = 1;
            leaves[i] = dag.addNode(node, addStrip(dag, 1, 10.0f * float(i)), 1.0f, {patch(kSinkWhileBuilding, 1, textureOf[size_t(i + 1)])}, box);
        }
        Node root;
        root.sphere = vcg::Sphere3f(vcg::Point3f(10, 0, 0), 20.0f);
        root.nvert = 5;
        root.nface = 3;
        dag.addNode(root, addStrip(dag, 3, 5.0f), 2.0f, {patch(leaves[0], 1, textureOf[0]), patch(leaves[1], 2, textureOf[0]), patch(leaves[2], 3, textureOf[0])}, box);
        DagOps ops(dag);
        ops.reverse();
        ops.saturate();
    }

    static PatchRecord patch(uint32_t node, uint32_t triangleOffset, uint32_t texture) {
        PatchRecord record;
        record.node = node;
        record.triangleOffset = triangleOffset;
        record.texture = texture;
        return record;
    }

    std::string save(const std::string& name, int threads) {
        BuildWorkers workers(threads);
        const std::string path = pathToUtf8(dir.file(name));
        ModelSaver(CompressionSettings(), workers).save(dag, store, path, "{}");
        return path;
    }
};

// Every texture a node names follows the first node (in the file) that names it; the others come last
void expectTexturesFollowTheirNodes(const std::string& path, const Model& model) {
    Bm3dReader reader = Bm3dReader::open(path);
    ASSERT_EQ(reader.sink(), 4u);
    std::vector<bool> seen(4, false);
    uint64_t end = alignUp(reader.nodes()[0].payloadOffset + reader.nodes()[0].payloadLength);
    for (uint32_t n = 0; n < 4; n++) {
        const NodeRecord& node = reader.nodes()[n];
        EXPECT_EQ(node.payloadOffset, n == 0 ? reader.header().indexOffset + reader.header().indexLength : end) << n;
        end = alignUp(node.payloadOffset + node.payloadLength);
        const int64_t texture = reader.nodeTexture(n);
        ASSERT_GE(texture, 0) << n;
        if (!seen[size_t(texture)]) {
            seen[size_t(texture)] = true;
            EXPECT_EQ(reader.textures()[size_t(texture)].offset, end) << "the texture of node " << n;
            end = alignUp(end + reader.textures()[size_t(texture)].length);
        }
    }
    for (uint32_t t = 0; t < 4; t++)
        if (!seen[t]) {
            EXPECT_EQ(reader.textures()[t].offset, end) << "the texture no node names, " << t;
            end = alignUp(end + reader.textures()[t].length);
        }
    EXPECT_EQ(reader.header().metadataOffset, end);
    for (uint32_t t = 0; t < 4; t++)
        EXPECT_EQ(reader.readTexture(t), model.images[t]) << t;
}

TEST(ModelSaver, theTextureOfANodeFollowsItsPayloadAndAnUnusedOneIsLast) {
    // the root has texture 2, the leaves 0, 1 and 0 (the first and the last leaf share texture 0; 3 is no one's)
    Model model({2, 0, 1, 0});
    expectTexturesFollowTheirNodes(model.save("saved.bm3d", 1), model);
    Bm3dReader reader = Bm3dReader::open(pathToUtf8(model.dir.file("saved.bm3d")));
    // the nodes are in the order of the graph: the root first, then the leaves from the last made
    EXPECT_EQ(reader.nodeTexture(0), 2);
    EXPECT_EQ(reader.nodeTexture(1), 0);
    EXPECT_EQ(reader.nodeTexture(2), 1);
    EXPECT_EQ(reader.nodeTexture(3), 0);
    // the shared texture is after node 1, the first node that names it, and node 3 has nothing after it
    EXPECT_EQ(reader.textures()[0].offset, alignUp(reader.nodes()[1].payloadOffset + reader.nodes()[1].payloadLength));
    EXPECT_EQ(reader.nodes()[3].payloadOffset, alignUp(reader.nodes()[2].payloadOffset + reader.nodes()[2].payloadLength) +
                                                   alignUp(reader.textures()[1].length));
    EXPECT_GT(reader.textures()[3].offset, reader.nodes()[3].payloadOffset);
}

TEST(ModelSaver, theFileIsTheSameWithAnyNumberOfThreads) {
    Model model({3, 1, 2, 0});
    const std::string one = model.save("one.bm3d", 1);
    expectTexturesFollowTheirNodes(one, model);
    for (int threads : {2, 4, 16}) {
        const std::string other = model.save("t" + std::to_string(threads) + ".bm3d", threads);
        expectTexturesFollowTheirNodes(other, model);
        EXPECT_EQ(Bm3dReader::open(other).contentHash(), Bm3dReader::open(one).contentHash()) << threads;
    }
}

TEST(ModelSaver, aTextureThatWasNeverStoredEndsTheSaveAndLeavesNoFile) {
    // texture 3 is named by no node, so it is written last, after the nodes; it has no content
    Model model({2, 0, 1, 0}, false);
    EXPECT_THROW(model.save("saved.bm3d", 2), Error);
    for (const std::string& name : model.dir.list())
        EXPECT_EQ(name.find(".bm3d"), std::string::npos) << name;
}

}  // namespace
