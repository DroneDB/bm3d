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
#include "objloader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

#include "../../common/error.h"
#include "../../common/pathutil.h"
#include "../../common/textparse.h"
#include "finite.h"

using namespace bm3d::detail;

#define RED(c) (c >> 24) 
#define GREEN(c) ((c >> 16) & 0xff)
#define BLUE(c) ((c >> 8) & 0xff)
#define ALPHA(c) (c & 0xff)

namespace {

//a line of the file for an error message
std::string excerpt(const char *line) {
	const size_t max = 200;
	std::string text(line, std::min(std::strlen(line), max));
	if(std::strlen(line) > max)
		text += "...";
	return text;
}

bool endsToken(char c) {
	return c == '\0' || text::isSpace(c) || c == '#';
}

//255 times a value of the material, in 0..255
uint32_t channel(float value) {
	const float scaled = 255.0f * value;
	return scaled <= 0.0f ? 0u : scaled >= 255.0f ? 255u : uint32_t(scaled);
}

//The file name a map line gives (after its keyword), without the quotes some exporters put round it
std::string mapFileName(const std::string &line) {
	std::string name = text::trimmed(text::afterFirstWord(line));
	if (!name.empty() && name.front() == '"')
		name.erase(0, 1);
	if (!name.empty() && name.back() == '"')
		name.pop_back();
	return name;
}

//The colour of a vertex line, from what follows its x y z: `v x y z r g b` has one, `v x y z`
//has none and `v x y z w` has a weight, which is not a colour (nor is anything else than three
//numbers). The colour is in 0..1, unless a component of this vertex is more than 1: then it is in
//0..255. Sets color to red, green and blue in 0..255.
bool parseVertexColor(const char *p, unsigned char color[3]) {
	double value[4];
	int n = 0;
	while(n < 4 && text::parseDouble(p, value[n]))
		n++;
	if(n != 3)
		return false;
	const bool bytes = value[0] > 1.0 || value[1] > 1.0 || value[2] > 1.0;
	for(int k = 0; k < 3; k++)
		color[k] = bytes ? (unsigned char)std::min(255.0, std::max(0.0, std::round(value[k]))) : (unsigned char)channel((float)value[k]);
	return true;
}

}

ObjLoader::ObjLoader(const std::string &filename, const std::string &_mtl):
	filename(filename),
	mtl(_mtl),
	vertices("cache_plyvertex"),
	n_vertices(0),
	n_triangles(0) {

	if(!file.open(filename))
		throw Error("could not open file " + filename);
	std::error_code sizeError;
	file_size = std::filesystem::file_size(nativePath(filename), sizeError);
	if(sizeError)
		file_size = 0; //the reading goes on and tells the size when it is read

	readMTL();
}

ObjLoader::~ObjLoader() {
	file.close();
}


//reads the texture coordinates (and counts the normals, which nothing reads but which a
//face may refer to)
void ObjLoader::cacheTextureUV() {

	vtxtuv.reserve(n_vertices * 2);

	file.seek(0);
	const char *line;
	size_t length;
	while (file.readLine(line, length)) {
		meter.at(file_size + file.pos());
		if (line[0] != 'v')            //skip all irrelevant staff
			continue;

		if (line[1] == 't' && text::isSpace(line[2])) {      //skip other properties
			//vt u [v [w]]: v is optional and 0 when missing, w is not used
			float vt0 = 0.0, vt1 = 0.0;
			const char *p = line + 3;
			//parseFloat refuses a NaN, an infinity and a number beyond a float
			const auto bad = [&]() {
				return Error("error parsing texture coordinate line " + excerpt(line) + " of obj file " + filename +
				             " (numbers from -" + std::to_string(int(MAX_TEXTURE_COORDINATE)) + " to " +
				             std::to_string(int(MAX_TEXTURE_COORDINATE)) + " are expected)");
			};
			if (!text::parseFloat(p, vt0) || !isUsableTexCoord(vt0))
				throw bad();
			p = text::skipSpaces(p);
			if (!endsToken(*p) && (!text::parseFloat(p, vt1) || !isUsableTexCoord(vt1)))
				throw bad();
			vtxtuv.push_back(vt0);
			vtxtuv.push_back(vt1);
		}//skipping other properties in OBJ
	}
}

void ObjLoader::readMTL() {

	const char *line;
	size_t length;

	if (!mtl.empty()) {
		if(!pathExists(mtl))
			throw Error("Could not find .mtl file: " + mtl);
	}

	if(mtl.empty()) { //look for mtllib
		while (file.readLine(line, length)) {
			if(strncmp(line, "mtllib", 6) != 0)
				continue;

			std::string m = text::trimmed(length > 7 ? std::string(line + 7) : std::string());
			m = joinPath(parentPath(filename), m);
			if (pathExists(m))
				mtl = m;
			break;
		}
	}
	if(mtl.empty()) { //assume the name is the same
		mtl = joinPath(parentPath(filename), completeBaseName(filename) + ".mtl");
	}

	if (!pathExists(mtl))
		return;

	InputFile f;
	if (!f.open(mtl))
		return;

	//the material being read; it is complete when the next one starts or the file ends
	struct Material {
		bool started = false;
		std::string tag;
		std::string texture;
		std::string alpha; //map_d: the image whose alpha (or luminance) cuts the texture out
		uint32_t R = 0xff000000, G = 0x00ff0000, B = 0x0000ff00, A = 255;
	} material;
	int cnt = 0;

	auto finish = [&]() {
		if (!material.started)
			return;
		colors_map[material.tag] = material.R + material.G + material.B + material.A;

		//a map_d without a map_Kd has no texture to cut out: the material is drawn in its colour
		if (!material.texture.empty()) {
			const std::string texture = resolveTexturePath(material.texture);
			const std::string alpha = material.alpha.empty() ? std::string() : resolveTexturePath(material.alpha);
			material_textures[material.tag] = addTexture(LoadTexture(texture, alpha));
		}
		cnt++;
		material = Material();
	};

	while (f.readLine(line, length)) {
		if (line[0] == '#')            //skip comments
			continue;

		const std::string str = text::simplified(line, length);
		const std::string word = text::firstWord(str);

		if (text::equalsNoCase(word, "newmtl")) {
			finish();
			material.started = true;
			material.tag = text::afterFirstWord(str);
			continue;
		}
		if (!material.started)
			continue;

		const char *args = str.c_str() + std::min(word.size() + 1, str.size());
		if (word == "d") {
			float d;
			if (text::parseFloat(args, d))
				material.A = channel(d);
		} else if (text::equalsNoCase(word, "map_kd")) {
			material.texture = mapFileName(str);
		} else if (text::equalsNoCase(word, "map_d")) {
			material.alpha = mapFileName(str);
		} else if (text::equalsNoCase(word, "kd")) {
			float r, g, b;
			if (text::parseFloat(args, r) && text::parseFloat(args, g) && text::parseFloat(args, b)) {
				material.R = channel(r) << 24;
				material.G = channel(g) << 16;
				material.B = channel(b) << 8;
			}
		}
	}
	finish();

	if (texture_filenames.size() > 0)
		has_textures = true;
	if (cnt)
		has_colors = true;
}

std::string ObjLoader::resolveTexturePath(std::string name) {
	sanitizeTextureFilepath(name);
	//a texture name is relative to the .mtl that names it; when the .mtl is in another folder and
	//the name is not found next to it, the .obj's folder is still tried, which is where every name
	//was looked up before.
	std::string nextToMtl = joinPath(parentPath(mtl), name);
	if (pathExists(nextToMtl))
		return nextToMtl;
	resolveTextureFilepath(filename, name);
	return name;
}

int32_t ObjLoader::addTexture(const LoadTexture &texture) {
	for (size_t i = 0; i < texture_filenames.size(); i++)
		if (texture_filenames[i] == texture)
			return int32_t(i);
	texture_filenames.push_back(texture);
	return int32_t(texture_filenames.size() - 1);
}

void ObjLoader::cacheVertices() {
	vertices.setElementsPerBlock(1<<20);
	file.seek(0);
	const char *line;
	size_t length;

	while(file.readLine(line, length)) {
		meter.at(file.pos());
		if(line[0] != 'v')
			continue;

		if(line[1] == 'n' && text::isSpace(line[2])) {
			n_normals++;
			continue;
		}
		if(!text::isSpace(line[1]))      //skip other properties
			continue;

		vertices.resize(n_vertices+1);
		Vertex &vertex = vertices[n_vertices];
		vertex = Vertex();
		n_vertices++;

		vcg::Point3d p;
		const char *s = line + 2;
		if(!text::parseDouble(s, p[0]) || !text::parseDouble(s, p[1]) || !text::parseDouble(s, p[2]))
			throw Error("error parsing vertex line " + excerpt(line) + " of obj file " + filename +
			            " (three finite numbers are expected)");

		//parsed finite, but a double beyond the range of a float is an infinity once stored: refused
		//by place, which also takes the origin off the position, in double
		const double position[3] = { p[0], p[1], p[2] };
		origin().place(position, vertex.v, [&]() {
			return "vertex " + std::to_string(n_vertices - 1) + " of obj file " + filename;
		});

		//A colour of the vertex is opaque: a vertex with an alpha of 0 has none
		unsigned char color[3];
		if(parseVertexColor(s, color)) {
			std::copy(color, color + 3, vertex.c);
			vertex.c[3] = 255;
			has_vertex_colors = true;
			has_colors = true;
		}
	}
}

void ObjLoader::setMaxMemory(uint64_t max_memory) {
	vertices.setMaxMemory(max_memory);
}

//An index of a face: 1 is the first element of the file, -1 the last one defined before the
//face. Returns it zero based.
int64_t ObjLoader::resolveIndex(int64_t index, uint64_t seen, uint64_t total, const char *what, const char *line) {
	int64_t resolved = -1;
	if(index > 0)
		resolved = index - 1;
	else if(index < 0)
		resolved = int64_t(seen) + index;
	if(index == 0 || resolved < 0 || uint64_t(resolved) >= total)
		throw Error(std::string("could not parse face: ") + what + " index " + std::to_string(index) +
		            " does not refer to an element of the file (it defines " + std::to_string(total) +
		            "): " + excerpt(line));
	return resolved;
}

void ObjLoader::parseFace(const char *line) {
	corners.clear();
	const char *p = line + 1; //'f'
	while(true) {
		p = text::skipSpaces(p);
		if(endsToken(*p))
			break;

		//v, v/vt, v/vt/vn or v//vn
		int64_t values[3] = {0, 0, 0};
		bool present[3] = {false, false, false};
		for(int k = 0; k < 3; k++) {
			if(k > 0) {
				if(*p != '/')
					break;
				p++;
			}
			if(endsToken(*p) || *p == '/') {
				if(k == 0)
					throw Error("could not parse face: " + excerpt(line));
				continue; //an empty texture coordinate or normal
			}
			if(!text::parseInteger(p, values[k]))
				throw Error("could not parse face: " + excerpt(line));
			present[k] = true;
		}
		if(!endsToken(*p)) //more than three indices, or something else after them
			throw Error("could not parse face: " + excerpt(line));

		Corner c;
		c.vertex = resolveIndex(values[0], seen_vertices, n_vertices, "vertex", line);
		c.uv = present[1] ? resolveIndex(values[1], seen_uvs, vtxtuv.size() / 2, "texture coordinate", line) : -1;
		c.normal = present[2] ? resolveIndex(values[2], seen_normals, n_normals, "normal", line) : -1;
		corners.push_back(c);
	}
	if(corners.size() < 3)
		throw Error("could not parse face: " + excerpt(line));
}


uint32_t ObjLoader::getTriangles(uint32_t size, Triangle *faces) {

	if (!cached) {
		//the file is read three times: for its vertices, for its texture coordinates and for its faces
		meter.begin(3 * file_size);
		cacheVertices();
		cacheTextureUV();
		cached = true;
	}

	file.seek(current_tri_pos);

	uint32_t R = (0x7fu << 24);
	uint32_t G = (0x7fu << 16);
	uint32_t B = (0x7fu << 8);

	uint32_t A = 255;
	uint32_t default_color = R + G + B + A;
	
	uint32_t count = 0;
	uint64_t cpos = current_tri_pos;
	const char *line;
	size_t length;

	while (count < size) {
		cpos = file.pos();
		meter.at(2 * file_size + cpos);
		if (!file.readLine(line, length)) {                     //end of file
			cpos = file.pos();
			meter.end(3 * file_size);
			break;
		}

		if (line[0] == 'v') {
			if (text::isSpace(line[1]))
				seen_vertices++;
			else if (line[1] == 't' && text::isSpace(line[2]))
				seen_uvs++;
			else if (line[1] == 'n' && text::isSpace(line[2]))
				seen_normals++;
			continue;
		}

		if (has_colors && text::startsWithWord(line, "usemtl")) {
			const std::string str = text::afterFirstWord(text::simplified(line, length));
			auto color = colors_map.find(str);
			current_color = color == colors_map.end() ? 0 : color->second;
			if (!current_color)
				current_color = default_color;

			const auto texture = material_textures.find(str);
			current_texture_id = texture == material_textures.end() ? -1 : texture->second;
			continue;
		}

		if (!text::startsWithWord(line, "f"))
			continue;

		try {
			parseFace(line);
		} catch(const Error &e) {
			throw Error(std::string(e.what()) + " (obj file " + filename + ")");
		}

		//a face of n corners is cut into n - 2 triangles
		const size_t valence = corners.size();
		if (count + (valence - 2) >= size)
			break;

		for (size_t m = 0; m + 2 < valence; m++) {
			Triangle &current = faces[count];
			const Corner *fan[3] = { &corners[0], &corners[m + 1], &corners[m + 2] };

			for (int k = 0; k < 3; k++) {
				current.vertices[k] = vertices[fan[k]->vertex];
				if (fan[k]->uv >= 0)
					for (int j = 0; j < 2; j++)
						current.vertices[k].t[j] = vtxtuv[fan[k]->uv * 2 + j];
			}
			current.tex = current_texture_id;
			//The colour of a vertex line wins over the colour of the material; the vertices of a model
			//with colours on some of them and no material are grey where they have none.
			const uint32_t color = has_colors && current_color ? current_color : has_vertex_colors ? default_color : 0;
			if (color) {
				for (int k = 0; k < 3; k++) {
					Vertex &vertex = current.vertices[k];
					if (vertex.c[3] != 0)
						continue;
					vertex.c[0] = RED(color);
					vertex.c[1] = GREEN(color);
					vertex.c[2] = BLUE(color);
					vertex.c[3] = ALPHA(color);
				}
			}
			current.node = 0;
			if (current.isDegenerate()) {
				continue;
			}
			else {
				count++;
				n_triangles++;
			}
		}
		cpos = file.pos();
	}


	current_tri_pos = cpos;

	return count;
}
