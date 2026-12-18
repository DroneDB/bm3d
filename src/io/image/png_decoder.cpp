// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "png_decoder.h"

#include <algorithm>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <png.h>

namespace bm3d::detail {

namespace {

const unsigned char PngSignature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

//What the callbacks of libpng reach: the bytes of the file and the first error. libpng reports an error
//by calling pngError, which must not return: it jumps back to the setjmp of the function that called into
//libpng. Those functions create no object with a destructor, so the jump skips none.
struct PngInput {
	const unsigned char *data = nullptr;
	size_t size = 0;
	size_t at = 0;
	char message[256] = {0};
};

extern "C" void pngError(png_structp png, png_const_charp message) {
	PngInput *input = static_cast<PngInput *>(png_get_error_ptr(png));
	std::snprintf(input->message, sizeof(input->message), "%s", message ? message : "damaged PNG image");
	png_longjmp(png, 1);
}

extern "C" void pngWarning(png_structp, png_const_charp) {}

extern "C" void pngRead(png_structp png, png_bytep out, size_t length) {
	PngInput *input = static_cast<PngInput *>(png_get_io_ptr(png));
	if(length > input->size - input->at)
		png_error(png, "the file ends before the image does");
	std::memcpy(out, input->data + input->at, length);
	input->at += length;
}

//The decoder of one file, destroyed at the end of the scope
class PngReader {
public:
	PngReader(const unsigned char *data, size_t size) {
		input.data = data;
		input.size = size;
		png = png_create_read_struct(PNG_LIBPNG_VER_STRING, &input, pngError, pngWarning);
		if(png)
			info = png_create_info_struct(png);
	}
	~PngReader() {
		if(png)
			png_destroy_read_struct(&png, info ? &info : nullptr, nullptr);
	}
	PngReader(const PngReader &) = delete;
	PngReader &operator=(const PngReader &) = delete;

	bool created() const { return png && info; }

	PngInput input;
	png_structp png = nullptr;
	png_infop info = nullptr;
};

//The image as the header says it is
struct PngHeader {
	uint32_t width = 0;
	uint32_t height = 0;
	int bitDepth = 0;
	int colorType = 0;
	bool interlaced = false;

	//the bytes of a row of RGBA samples, 8 or 16 bits each, which the rows are read as
	size_t rowBytes() const { return size_t(width) * 4 * (bitDepth == 16 ? 2 : 1); }
	//The pixels of a gray image of 2 to 8 bits whose gray is the transparent one have always been
	//black in the textures (the palette Qt made of the image had black for its transparent entry);
	//the other transparent pixels (a palette entry, a color of an RGB image) keep their colors.
	bool transparentIsBlack() const { return colorType == PNG_COLOR_TYPE_GRAY && bitDepth >= 2 && bitDepth <= 8; }
};

//Reads the chunks before the image. Called between the setjmp of the caller and the rest, as libpng is.
void readInfo(PngReader &reader, PngHeader &header) {
	png_structp png = reader.png;
	png_set_read_fn(png, &reader.input, pngRead);
	//stb, which read the textures before, checked no checksum and read the chunks it needed only
	png_set_crc_action(png, PNG_CRC_QUIET_USE, PNG_CRC_QUIET_USE);
	png_set_benign_errors(png, 1);
#ifdef PNG_IGNORE_ADLER32
	png_set_option(png, PNG_IGNORE_ADLER32, PNG_OPTION_ON);
#endif
	png_read_info(png, reader.info);
	png_uint_32 width = 0, height = 0;
	int interlace = PNG_INTERLACE_NONE;
	png_get_IHDR(png, reader.info, &width, &height, &header.bitDepth, &header.colorType, &interlace, nullptr, nullptr);
	header.width = width;
	header.height = height;
	header.interlaced = interlace != PNG_INTERLACE_NONE;
}

//The header of data; false, and the reason in error, when it cannot be read
bool readHeader(PngReader &reader, PngHeader &header, std::string &error) {
	if(!reader.created()) {
		error = "no memory for the PNG decoder";
		return false;
	}
	if(setjmp(png_jmpbuf(reader.png))) {
		error = reader.input.message;
		return false;
	}
	readInfo(reader, header);
	return true;
}

//Asks libpng for rows of RGBA samples: palette and gray images become RGB, the transparency chunk the
//alpha, samples of fewer than 8 bits 8 bits, and an image without alpha gets an opaque one. Returns
//the number of passes the rows are read in.
int setRgbaRows(PngReader &reader, const PngHeader &header, std::string &error) {
	png_structp png = reader.png;
	if(setjmp(png_jmpbuf(png))) {
		error = reader.input.message;
		return 0;
	}
	if(header.colorType == PNG_COLOR_TYPE_PALETTE)
		png_set_palette_to_rgb(png);
	if(header.colorType == PNG_COLOR_TYPE_GRAY && header.bitDepth < 8)
		png_set_expand_gray_1_2_4_to_8(png);
	const bool transparency = png_get_valid(png, reader.info, PNG_INFO_tRNS) != 0;
	if(transparency)
		png_set_tRNS_to_alpha(png);
	if(!(header.colorType & PNG_COLOR_MASK_COLOR))
		png_set_gray_to_rgb(png);
	if(!(header.colorType & PNG_COLOR_MASK_ALPHA) && !transparency)
		png_set_add_alpha(png, header.bitDepth == 16 ? 0xffff : 0xff, PNG_FILLER_AFTER);
	const int passes = png_set_interlace_handling(png);
	png_read_update_info(png, reader.info);
	if(png_get_rowbytes(png, reader.info) != header.rowBytes()) {
		error = "the PNG image has a layout that is not read";
		return 0;
	}
	return passes;
}

//Reads `rows` rows of the image into `into`, one after the other (rowBytes apart), each `passes` times
//(an interlaced image is read whole: each pass fills in the pixels of the rows the ones before left)
bool readRows(PngReader &reader, unsigned char *into, size_t rowBytes, uint32_t rows, int passes, std::string &error) {
	png_structp png = reader.png;
	if(setjmp(png_jmpbuf(png))) {
		error = reader.input.message;
		return false;
	}
	for(int pass = 0; pass < passes; pass++)
		for(uint32_t y = 0; y < rows; y++)
			png_read_row(png, into + size_t(y) * rowBytes, nullptr);
	return true;
}

//A sample of 16 bits, high byte first, scaled to 8 with rounding, as libpng scales them (stb would drop the
//low byte)
inline unsigned sample16(const unsigned char *at) {
	return ((unsigned(at[0]) << 8 | unsigned(at[1])) + 128) / 257;
}

//The pixels of a row of RGBA samples
void toPixels(const unsigned char *samples, const PngHeader &header, uint32_t *pixels) {
	const bool black = header.transparentIsBlack();
	if(header.bitDepth == 16) {
		for(uint32_t x = 0; x < header.width; x++, samples += 8)
			pixels[x] = Image::rgba(sample16(samples), sample16(samples + 2), sample16(samples + 4), sample16(samples + 6));
		return;
	}
	for(uint32_t x = 0; x < header.width; x++, samples += 4)
		pixels[x] = black && samples[3] == 0 ? Image::rgba(0, 0, 0, 0)
		                                     : Image::rgba(samples[0], samples[1], samples[2], samples[3]);
}

bool decodePng(const unsigned char *data, size_t size, RowSink &sink, std::string &error) {
	PngReader reader(data, size);
	PngHeader header;
	if(!readHeader(reader, header, error))
		return false;
	const int passes = setRgbaRows(reader, header, error);
	if(passes == 0)
		return false;
	if(!sink.begin(int(std::min<uint32_t>(header.width, INT32_MAX)), int(std::min<uint32_t>(header.height, INT32_MAX)), error))
		return false;
	const size_t rowBytes = header.rowBytes();
	if(passes == 1) {
		std::vector<unsigned char> row(rowBytes);
		for(uint32_t y = 0; y < header.height; y++) {
			if(!readRows(reader, row.data(), rowBytes, 1, 1, error))
				return false;
			toPixels(row.data(), header, sink.row(int(y)));
		}
	} else {
		std::vector<unsigned char> rows(rowBytes * header.height);
		if(!readRows(reader, rows.data(), rowBytes, header.height, passes, error))
			return false;
		for(uint32_t y = 0; y < header.height; y++)
			toPixels(rows.data() + size_t(y) * rowBytes, header, sink.row(int(y)));
	}
	sink.end();
	return true;
}

} //namespace

bool PngDecoder::matches(const unsigned char *data, size_t size) const {
	return size >= sizeof(PngSignature) && std::memcmp(data, PngSignature, sizeof(PngSignature)) == 0;
}

bool PngDecoder::decode(const unsigned char *data, size_t size, Image &image, std::string &error) const {
	ImageRowSink sink(image);
	if(decodePng(data, size, sink, error))
		return true;
	image = Image();
	return false;
}

bool PngDecoder::decodeRows(const unsigned char *data, size_t size, const ToneMap &, RowSink &sink,
                            std::string &error) const {
	return decodePng(data, size, sink, error);
}

bool PngDecoder::measure(const unsigned char *data, size_t size, ImageCost &cost) const {
	PngReader reader(data, size);
	PngHeader header;
	std::string error;
	if(!readHeader(reader, header, error))
		return false;
	cost = ImageCost::ofSize(header.width, header.height);
	//a row of samples, and the row libpng decodes and the one before it, which are no wider; an interlaced
	//image is read whole
	const uint64_t rowBytes = header.rowBytes();
	cost.decoding = header.interlaced ? sampleBytes(rowBytes, uint64_t(header.height) + 2, 1) : 3 * rowBytes;
	cost.inRows = !header.interlaced;
	return true;
}

} //namespace
