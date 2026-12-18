// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef BM3D_PNG_DECODER_H
#define BM3D_PNG_DECODER_H

#include <cstddef>
#include <string>

#include "image_decoder.h"

namespace bm3d::detail {

//PNG files (libpng), of every color type and bit depth, interlaced or not. The rows are handed out as
//they are decoded, so a texture is never whole in memory when its reader takes it a row at a time;
//an interlaced image is decoded whole first, which its passes need.
//
//The pixels are those stb gave before: palette and gray images become RGB, a transparency chunk
//(tRNS) becomes the alpha, samples of 16 bits are scaled to 8 with rounding, and the transparent
//gray of a gray image of 2 to 8 bits is black. Damaged checksums are not errors (stb did not read
//them), and neither is a damaged chunk that the image does not need.
class PngDecoder: public ImageDecoder {
public:
	bool matches(const unsigned char *data, size_t size) const override;
	bool decode(const unsigned char *data, size_t size, Image &image, std::string &error) const override;
	bool measure(const unsigned char *data, size_t size, ImageCost &cost) const override;
	bool decodeRows(const unsigned char *data, size_t size, const ToneMap &toneMap, RowSink &sink,
	                std::string &error) const override;
};

} //namespace

#endif // BM3D_PNG_DECODER_H
