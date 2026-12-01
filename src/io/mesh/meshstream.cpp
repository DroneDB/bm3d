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
#include <cmath>

#include "meshstream.h"
#include "meshloader.h"
#include "../../common/error.h"
#include "../../common/pathutil.h"



using namespace std;

Stream::Stream(const std::string &cachePrefix, const bm3d::detail::MeshLoaderRegistry &loaders,
               const bm3d::detail::Logger &log):
	has_colors(false),
	has_normals(false),
	has_textures(false),
	has_face_colors(false),
	cache_prefix(cachePrefix),
	registry(loaders),
	logger(log),
	current_triangle(0),
	current_block(0) {
}

//The loader for the format of a file, told by the extension of its name (any case); anything the
//registry does not know is refused, naming the formats it does.
std::unique_ptr<MeshLoader> Stream::getLoader(const std::string &file, const std::string &material) {
	bm3d::detail::MeshLoaderContext context;
	context.materialLibrary = material;
	context.scratchPrefix = cache_prefix + "_plyvertex";
	context.logger = logger;
	context.origin = &input_origin;
	context.progress = read_progress;
	return registry.create(file, context);
}

void Stream::load(MeshLoader *loader) {
	loadMesh(loader);
	vertex_count += loader->vertexCount();
	single_precision_positions |= loader->storesSinglePrecisionPositions();
	has_colors &= loader->hasColors();
	has_face_colors &= loader->hasFaceColors();
	has_normals &= loader->hasNormals();
	has_textures &= loader->hasTextures();

	if(has_textures) {
		for(auto tex: loader->textureFilenames()) {
			textures.push_back(tex);
		}
		for(size_t i = 0; i < textures.size(); i++)
			textures[i].tiled = tiling.tiled(i);
	}
}

void Stream::load(const std::vector<std::string> &paths, const std::string &material) {

	has_colors = true;
	has_normals = true;
	has_textures = true;
	has_face_colors = true;
	for(const std::string &file: paths) {
		std::unique_ptr<MeshLoader> loader = getLoader(file, material);
		load(loader.get());
		//box.Add(loader->box); //this lineB AFTER the mesh is streamed
	}
	current_triangle = 0;
	flush();
}


void Stream::clear() {
	clearVirtual();
	levels.clear();
	order.clear();
	textures.clear();
	tiling.clear();
	vertex_count = 0;
	current_triangle = 0;
	current_block = 0;
	box = vcg::Box3f();
}

//bit twiddling hacks
uint64_t Stream::getLevel(int64_t v) {
	static const int MultiplyDeBruijnBitPosition[32] =  {
		0, 1, 28, 2, 29, 14, 24, 3, 30, 22, 20, 15, 25, 17, 4, 8,
		31, 27, 13, 23, 21, 19, 16, 7, 26, 12, 18, 6, 11, 5, 10, 9
	};
	return MultiplyDeBruijnBitPosition[((unsigned int)((v & -v) * 0x077CB531U)) >> 27];
}

void Stream::computeOrder() {
	order.clear();
	for(int level = levels.size()-1; level >= 0; level--) {
		std::vector<uint64_t> &level_blocks = levels[level];
		for(unsigned int i = 0; i < level_blocks.size(); i++) {
			order.push_back(level_blocks[i]);
		}
	}
}



//SOUP

StreamSoup::StreamSoup(const std::string &prefix, const bm3d::detail::MeshLoaderRegistry &registry,
                       const bm3d::detail::Logger &logger):
	Stream(prefix, registry, logger),
	VirtualTriangleSoup(prefix) {
}

void StreamSoup::loadMesh(MeshLoader *loader) {
	loader->setMaxMemory(maxMemory());
	loader->setTextureOffset(textures.size());
	tiling.begin(textures.size(), loader->textureFilenames().size());
	//get 128Mb of data
	uint32_t length = (1<<20); //times 52 bytes.
	std::unique_ptr<Triangle[]> triangles(new Triangle[length]);
	while(true) {
		int count = loader->getTriangles(length, triangles.get());
		if(count == 0) break;
		for(int i = 0; i < count; i++) {
			assert(triangles[i].node == 0);
			for(int k = 0; k < 3; k++)
				countUvVertex(triangles[i].vertices[k], triangles[i].tex);
			tiling.add(triangles[i]);
			pushTriangle(triangles[i]);
		}
	}
}

//count distinct corners with HyperLogLog
void StreamSoup::countUvVertex(const Vertex &v, const int tex) {
	//hash `FNV-1a` over the fields TMesh::splitSeams compares
	auto h = 14695981039346656037ull;
	auto fnv = [&h](const void *data, const size_t n) {
		const auto b = static_cast<const unsigned char *>(data);
		for(size_t i = 0; i < n; i++)
			h = (h ^ b[i]) * 1099511628211ull;
	};
	fnv(v.v, sizeof(v.v));
	fnv(v.t, sizeof(v.t));
	fnv(&tex, sizeof(tex));

	//finalizer `splitmix64` as FNV mixes the high bits poorly but HyperLogLog uses them
	auto finalize = [](uint64_t x) {
		x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
		x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
		return x ^ (x >> 31);
	};
	h = finalize(h);

	uint64_t reg = h >> (64 - UvVerticesHllBits);
	uint64_t rest = h << UvVerticesHllBits;
	uint8_t rank = 1; //position of the first 1 bit
	while(rank <= 64 - UvVerticesHllBits && !(rest & (1ull << 63))) {
		rest <<= 1;
		rank++;
	}
	if(rank > uv_vertices_hll[reg])
		uv_vertices_hll[reg] = rank;
}

double StreamSoup::estimatedUvVertices() const {
	const double m = uv_vertices_hll.size();
	const double alpha = 0.7213/(1 + 1.079/m);
	double sum = 0;
	auto empty = 0;
	for(const uint8_t r: uv_vertices_hll) {
		sum += std::ldexp(1.0, -r);
		if(r == 0) empty++;
	}
	double estimate = alpha * m * m / sum;
	if(estimate <= 2.5*m && empty > 0)
		estimate = m * std::log(m/empty);
	return estimate;
}

void StreamSoup::pushTriangle(Triangle &triangle) {

	//ignore degenerate faces
	vcg::Point3f v[3];
	for(int k = 0; k < 3; k++) {
		v[k] = vcg::Point3f(triangle.vertices[k].v);
		box.Add(v[k]);
	}

	/* MOVED TO LOADER AND SIMPLIFIER */
	/*ignore degenerate faces
	if(v[0] == v[1] || v[1] == v[2] || v[2] == v[0])
		return; */

	uint64_t level = getLevel(current_triangle);
	assert(levels.size() >= level);

	uint64_t block = 0;
	if(levels.size() == level) {  //need to add a level
		levels.push_back(std::vector<uint64_t>());
		block = addBlock(level);

	} else {
		block = levels[level].back();
		if(isBlockFull(block))
			block = addBlock(level);
	}

	Soup soup = get(block);
	soup.push_back(triangle);

	current_triangle++;
}

Soup StreamSoup::streamTriangles() {
	if(current_block == 0)
		computeOrder();
	if(current_block == order.size())
		return Soup(NULL, NULL, 0);

	flush(); //save memory
	uint64_t block = order[current_block];
	current_block++;

	return get(block);
}

void StreamSoup::clearVirtual() {
	VirtualTriangleSoup::clear();
}

uint64_t StreamSoup::addBlock(uint64_t level) {
	uint64_t block = VirtualTriangleSoup::addBlock();
	levels[level].push_back(block);
	return block;
}
