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
#ifndef BM3D_MESHLOADER_H
#define BM3D_MESHLOADER_H

#include <string>
#include <cstdint>
#include <vector>
#include "input_origin.h"
#include "trianglesoup.h"
#include "../../common/work_progress.h"

class LoadTexture {
public:
	LoadTexture(const std::string &name = std::string(), const std::string &alpha = std::string()):
		filename(name), alphaFilename(alpha) {}
	std::string filename; //UTF-8
	//The image that cuts the texture out (UTF-8): empty for an opaque texture, the texture itself
	//for its own alpha, or a mask, whose alpha (or luminance, when it is opaque) is the alpha
	std::string alphaFilename;
	uint32_t width = 0;
	uint32_t height = 0;
	//Whether the triangles that use it repeat it over the surface (see TextureTiling), known once
	//the whole mesh has been read
	bool tiled = false;

	bool isCutout() const { return !alphaFilename.empty(); }
	//Whether the image that cuts it out is another file
	bool hasMask() const { return isCutout() && alphaFilename != filename; }
	bool operator==(const LoadTexture &other) const {
		return filename == other.filename && alphaFilename == other.alphaFilename;
	}
};

class MeshLoader {
public:
	MeshLoader(): has_colors(false), has_normals(false), has_textures(false) {}
	virtual ~MeshLoader() {}
	MeshLoader(const MeshLoader &) = delete;
	MeshLoader &operator=(const MeshLoader &) = delete;

	//What the loader shares with the others of the same build, given before it reads: the origin
	//that the positions of all the files are placed relative to (the first position read sets it),
	//and who is told how far the reading has got. Either may be null: a loader that is not
	//attached keeps an origin of its own and tells nobody.
	void attach(bm3d::detail::InputOrigin *sharedOrigin, bm3d::detail::WorkProgress *progress) {
		if(sharedOrigin)
			origin_ = sharedOrigin;
		meter.attach(progress);
	}

	virtual void setMaxMemory(uint64_t max_memory) = 0;
	//returns actual number of triangles to pointers, memory must be allocated //if null, ignore.
	virtual uint32_t getTriangles(uint32_t size, Triangle *triangle) = 0;
	virtual bool hasColors() { return has_colors; } //call this
	virtual bool hasNormals() { return has_normals; } //call this
	virtual bool hasTextures() { return has_textures; }
	//Whether the colours are those of faces (a material, the colour of an STL face), which every
	//corner of a face has, rather than of vertices, which vary over the surface; once the whole mesh
	//has been read
	virtual bool hasFaceColors() const { return false; }
	//Whether the file stores the coordinates of the positions as 32 bit floats, once the loader has
	//been made: what it lost of a position far from the origin is not in the file to be found
	virtual bool storesSinglePrecisionPositions() const { return false; }
	//the vertices the file defines, once the whole mesh has been read (an STL file repeats a vertex
	//for each of the triangles that has it, and defines three for each)
	virtual uint64_t vertexCount() const = 0;
	
	//the textures the materials of the file name, once the loader has been made
	const std::vector<LoadTexture> &textureFilenames() const { return texture_filenames; }
	//the index in the stream of the first texture of this loader: the triangles it returns refer
	//to its textures by their index plus this
	void setTextureOffset(int offset) { texOffset = offset; }

protected:
	//the origin positions are placed relative to (see InputOrigin::place)
	bm3d::detail::InputOrigin &origin() { return *origin_; }
	//the position of the reading in the units the loader expects (see WorkMeter)
	bm3d::detail::WorkMeter meter;

	std::vector<LoadTexture> texture_filenames;
	int texOffset = 0;
	bool has_colors;
	bool has_normals;
	bool has_textures;

	void sanitizeTextureFilepath (std::string &textureFilepath);
	void resolveTextureFilepath (const std::string &modelFilepath, std::string &textureFilepath);

private:
	bm3d::detail::InputOrigin ownOrigin_;
	bm3d::detail::InputOrigin *origin_ = &ownOrigin_;
};

#endif // BM3D_MESHLOADER_H
