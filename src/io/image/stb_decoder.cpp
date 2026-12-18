// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "stb_decoder.h"

#include <algorithm>
#include <cstdint>

//stb decodes the formats that are too small to need a library of their own (and no others). PNG is
//read by libpng (png_decoder), which hands the rows out as it decodes them and has no limit of 2 GiB
//on the decoded image; JPEG stays with libjpeg-turbo, whose output stb's does not reproduce.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#include <stb_image.h>

namespace bm3d::detail {

namespace {

//Takes over the RGBA samples stb allocated, rows from the top, and frees them
void makeImage(stbi_uc *rgba, int width, int height, Image &image) {
	try {
		image = Image(width, height);
	} catch(...) {
		stbi_image_free(rgba);
		throw;
	}
	const stbi_uc *from = rgba;
	for(int y = 0; y < image.height(); y++) {
		uint32_t *pixels = image.scanLine(y);
		for(int x = 0; x < image.width(); x++, from += 4)
			pixels[x] = Image::rgba(from[0], from[1], from[2], from[3]);
	}
	stbi_image_free(rgba);
}

bool readStb(const unsigned char *data, size_t size, Image &image, std::string &error) {
	if(size > 0x7fffffffu) {
		error = "the file is too large";
		return false;
	}
	int width = 0, height = 0, components = 0;
	if(stbi_info_from_memory(data, int(size), &width, &height, &components) &&
	   !textureSizeAllowed(uint64_t(width), uint64_t(height), error))
		return false;
	stbi_uc *rgba = stbi_load_from_memory(data, int(size), &width, &height, &components, 4);
	if(rgba) {
		makeImage(rgba, width, height, image);
		return true;
	}
	const char *reason = stbi_failure_reason();
	error = reason ? reason : "unknown image format";
	return false;
}

} //namespace

bool StbDecoder::matches(const unsigned char *, size_t) const {
	return true;
}

bool StbDecoder::decode(const unsigned char *data, size_t size, Image &image, std::string &error) const {
	return readStb(data, size, image, error);
}

bool StbDecoder::measure(const unsigned char *data, size_t size, ImageCost &cost) const {
	int width = 0, height = 0, components = 0;
	if(size > 0x7fffffffu || !stbi_info_from_memory(data, int(size), &width, &height, &components))
		return false;
	cost = ImageCost::ofSize(uint64_t(width), uint64_t(height));
	//stb makes a picture of its own of four samples, out of the rows of the file, and then the pixels are made
	//out of it: what it keeps besides the pixels is the larger of the two
	const uint64_t picture = sampleBytes(uint64_t(width), uint64_t(height), 4);
	const uint64_t rows = sampleBytes(uint64_t(width), uint64_t(height), uint64_t(components));
	cost.decoding = std::max(picture, picture + rows - std::min(picture + rows, cost.pixels));
	return true;
}

} //namespace
