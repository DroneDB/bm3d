// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef BM3D_IMAGE_DECODER_H
#define BM3D_IMAGE_DECODER_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "image.h"
#include "tone_map.h"

namespace bm3d::detail {

//The size of an image and the memory that reading it takes, told by its header
struct ImageCost {
	uint64_t width = 0;
	uint64_t height = 0;
	uint64_t pixels = 0;   //the pixels it is decoded to (an Image of its size)
	uint64_t decoding = 0; //what the decoder keeps besides them while it decodes, at most
	uint64_t samples = 0;  //what counting its samples wider than 8 bits takes; 0 when it has none to count
	//Whether the decoder hands the rows to a RowSink as it decodes them (ImageDecoder::decodeRows), with
	//no picture of its own of the whole image: false when it decodes the whole image first
	bool inRows = false;

	//The cost of an image of width x height pixels, with nothing besides its pixels
	static ImageCost ofSize(uint64_t width, uint64_t height);
};

//What takes the rows of an image as they are decoded, from the top: begin() with the size, then row(y)
//once for each y from 0 to height - 1, in that order (the row before is written whole when the next is
//asked for), then end(). The pixels are 0xAARRGGBB, as those of an Image.
class RowSink {
public:
	virtual ~RowSink() {}
	//Before the first row: false, and the reason in error, when an image of this size is not taken
	virtual bool begin(int width, int height, std::string &error) = 0;
	//Where the width pixels of row y are written
	virtual uint32_t *row(int y) = 0;
	//After the last row
	virtual void end() = 0;
};

//The sink that makes the whole image: what decode() gives
class ImageRowSink: public RowSink {
public:
	explicit ImageRowSink(Image &image): image_(image) {}
	bool begin(int width, int height, std::string &error) override;
	uint32_t *row(int y) override { return image_.scanLine(y); }
	void end() override {}

private:
	Image &image_;
};

//Decodes one family of image formats from data in memory. The alpha channel of an image is kept
//(255 for an image without one) and its colors as they are stored, not multiplied by the alpha (a
//pixel that is transparent keeps the color it has in the file). The samples wider than 8 bits that
//are read as data (below) are opaque.
//
//A decoder that reads samples wider than 8 bits as data (the 16 bit and float samples of a TIFF,
//which hold reflectance or radiance) maps them to 8 bits with a ToneMap: decode() with a stretch
//of the samples of the image, decodeToneMapped() with the one it is given, which the builder makes
//from every texture of a model so that the pieces of a texture atlas get the same brightness.
class ImageDecoder {
public:
	virtual ~ImageDecoder() {}

	//Whether the data starts the way this decoder's formats do. Only the first bytes are looked at.
	virtual bool matches(const unsigned char *data, size_t size) const = 0;
	//Decodes data into image. False, and the reason in error (UTF-8), when it cannot be decoded;
	//throws std::bad_alloc when there is no memory for the pixels.
	virtual bool decode(const unsigned char *data, size_t size, Image &image, std::string &error) const = 0;

	//What reading the image takes. False when the header cannot be read (decoding it says why).
	virtual bool measure(const unsigned char *data, size_t size, ImageCost &cost) const = 0;

	//Adds the samples of data that are wider than 8 bits to samples. False, and nothing added, when
	//the image has none or cannot be read (decoding it says why); the decoders of the formats that
	//have none keep this default.
	virtual bool addWideSamples(const unsigned char *data, size_t size, SampleHistogram &samples) const;
	//decode(), with the samples wider than 8 bits mapped by toneMap; the default is decode().
	virtual bool decodeToneMapped(const unsigned char *data, size_t size, const ToneMap &toneMap, Image &image,
	                              std::string &error) const;
	//Decodes data into sink, with the samples wider than 8 bits mapped by toneMap. False, and the reason in
	//error, when it cannot be decoded or sink does not take its size; the rows given before stay given. The
	//default decodes the whole image (decodeToneMapped) and then gives its rows: a decoder whose measure()
	//says inRows hands them as it decodes them.
	virtual bool decodeRows(const unsigned char *data, size_t size, const ToneMap &toneMap, RowSink &sink,
	                        std::string &error) const;
};

//The decoders of the texture formats, in the order they are asked: the first whose matches() holds
//reads the data, so the format of a file is told by its content and not by the extension.
class ImageDecoderRegistry {
public:
	void add(std::unique_ptr<ImageDecoder> decoder);

	//The decoder for data, or null when none matches
	const ImageDecoder *find(const unsigned char *data, size_t size) const;

	//Decodes data with the decoder that matches it; false, and the reason in error, when none does
	//or it fails.
	bool decode(const unsigned char *data, size_t size, Image &image, std::string &error) const;
	//The same, with the samples wider than 8 bits mapped by toneMap
	bool decode(const unsigned char *data, size_t size, const ToneMap &toneMap, Image &image, std::string &error) const;
	//ImageDecoder::measure of the decoder that matches data; false when none does
	bool measure(const unsigned char *data, size_t size, ImageCost &cost) const;
	//ImageDecoder::addWideSamples of the decoder that matches data; false when none does
	bool addWideSamples(const unsigned char *data, size_t size, SampleHistogram &samples) const;
	//ImageDecoder::decodeRows of the decoder that matches data; false, and the reason in error, when none does
	//or it fails
	bool decodeRows(const unsigned char *data, size_t size, const ToneMap &toneMap, RowSink &sink, std::string &error) const;

	//JPEG, PNG, WebP, TIFF and, for what is left, the decoder of stb (BMP, GIF, TGA). A TIFF is
	//read only when the program is built with BM3D_WITH_TIFF (the default); without it the
	//file is refused with an error that says so.
	static const ImageDecoderRegistry &standard();

private:
	std::vector<std::unique_ptr<ImageDecoder>> decoders_;
};

//What a texture file is read for: its colors only (every pixel opaque, which the colors of a model
//are), or its colors and its alpha (the texture of a cutout, or the mask of one)
enum class ImageAlpha { Drop, Keep };

//Reads a texture file with the decoders of `registry`. Returns a null image, and the reason in
//error (UTF-8), when the file cannot be opened or read as an image.
Image loadImage(const std::string &path, std::string &error, ImageAlpha alpha = ImageAlpha::Drop,
                const ImageDecoderRegistry &registry = ImageDecoderRegistry::standard());
//The same, with the samples wider than 8 bits mapped by toneMap
Image loadImage(const std::string &path, const ToneMap &toneMap, std::string &error,
                ImageAlpha alpha = ImageAlpha::Drop,
                const ImageDecoderRegistry &registry = ImageDecoderRegistry::standard());
//Reads a texture file into sink, a row at a time (see ImageDecoder::decodeRows), with its alpha as asked: false,
//and the reason in error (UTF-8), when the file cannot be opened or read as an image
bool readImageRows(const std::string &path, const ToneMap &toneMap, RowSink &sink, std::string &error,
                   ImageAlpha alpha = ImageAlpha::Drop,
                   const ImageDecoderRegistry &registry = ImageDecoderRegistry::standard());
//What reading the texture file takes (see ImageDecoder::measure). False when its header cannot be read:
//loading it then says why.
bool measureImage(const std::string &path, ImageCost &cost,
                  const ImageDecoderRegistry &registry = ImageDecoderRegistry::standard());
//Adds the samples of the texture file that are wider than 8 bits to samples (see
//ImageDecoder::addWideSamples). False when it has none or the file cannot be read: loading it then
//says why.
bool addWideSamples(const std::string &path, SampleHistogram &samples,
                    const ImageDecoderRegistry &registry = ImageDecoderRegistry::standard());

} //namespace

#endif // BM3D_IMAGE_DECODER_H
