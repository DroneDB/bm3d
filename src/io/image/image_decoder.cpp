// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "image_decoder.h"

#include <algorithm>
#include <cstring>
#include <new>

#include "jpeg_codec.h"
#include "png_decoder.h"
#include "stb_decoder.h"
#include "tiff_decoder.h"
#include "webp_codec.h"
#include "../../common/error.h"
#include "../../common/mappedfile.h"

namespace bm3d::detail {

ImageCost ImageCost::ofSize(uint64_t width, uint64_t height) {
	ImageCost cost;
	cost.width = width;
	cost.height = height;
	cost.pixels = sampleBytes(width, height, sizeof(uint32_t));
	return cost;
}

bool ImageRowSink::begin(int width, int height, std::string &error) {
	if(!textureSizeAllowed(uint64_t(std::max(width, 0)), uint64_t(std::max(height, 0)), error))
		return false;
	image_ = Image(width, height);
	return true;
}

bool ImageDecoder::addWideSamples(const unsigned char *, size_t, SampleHistogram &) const {
	return false;
}

bool ImageDecoder::decodeRows(const unsigned char *data, size_t size, const ToneMap &toneMap, RowSink &sink,
                              std::string &error) const {
	Image image;
	if(!decodeToneMapped(data, size, toneMap, image, error))
		return false;
	if(!sink.begin(image.width(), image.height(), error))
		return false;
	const size_t rowBytes = size_t(image.width()) * sizeof(uint32_t);
	for(int y = 0; y < image.height(); y++)
		std::memcpy(sink.row(y), image.scanLine(y), rowBytes);
	sink.end();
	return true;
}

bool ImageDecoder::decodeToneMapped(const unsigned char *data, size_t size, const ToneMap &, Image &image,
                                    std::string &error) const {
	return decode(data, size, image, error);
}

void ImageDecoderRegistry::add(std::unique_ptr<ImageDecoder> decoder) {
	decoders_.push_back(std::move(decoder));
}

const ImageDecoder *ImageDecoderRegistry::find(const unsigned char *data, size_t size) const {
	for(const auto &decoder: decoders_)
		if(decoder->matches(data, size))
			return decoder.get();
	return nullptr;
}

bool ImageDecoderRegistry::decode(const unsigned char *data, size_t size, Image &image, std::string &error) const {
	const ImageDecoder *decoder = find(data, size);
	if(!decoder) {
		error = "unknown image format";
		return false;
	}
	return decoder->decode(data, size, image, error);
}

bool ImageDecoderRegistry::decode(const unsigned char *data, size_t size, const ToneMap &toneMap, Image &image,
                                  std::string &error) const {
	const ImageDecoder *decoder = find(data, size);
	if(!decoder) {
		error = "unknown image format";
		return false;
	}
	return decoder->decodeToneMapped(data, size, toneMap, image, error);
}

bool ImageDecoderRegistry::decodeRows(const unsigned char *data, size_t size, const ToneMap &toneMap, RowSink &sink,
                                      std::string &error) const {
	const ImageDecoder *decoder = find(data, size);
	if(!decoder) {
		error = "unknown image format";
		return false;
	}
	return decoder->decodeRows(data, size, toneMap, sink, error);
}

bool ImageDecoderRegistry::measure(const unsigned char *data, size_t size, ImageCost &cost) const {
	const ImageDecoder *decoder = find(data, size);
	return decoder && decoder->measure(data, size, cost);
}

bool ImageDecoderRegistry::addWideSamples(const unsigned char *data, size_t size, SampleHistogram &samples) const {
	const ImageDecoder *decoder = find(data, size);
	return decoder && decoder->addWideSamples(data, size, samples);
}

const ImageDecoderRegistry &ImageDecoderRegistry::standard() {
	static const ImageDecoderRegistry registry = [] {
		ImageDecoderRegistry made;
		made.add(std::unique_ptr<ImageDecoder>(new JpegDecoder));
		made.add(std::unique_ptr<ImageDecoder>(new PngDecoder));
		made.add(std::unique_ptr<ImageDecoder>(new WebpDecoder));
		made.add(std::unique_ptr<ImageDecoder>(new TiffDecoder));
		//the formats stb reads have no signature in common (a TGA has none), so it takes the rest
		made.add(std::unique_ptr<ImageDecoder>(new StbDecoder));
		return made;
	}();
	return registry;
}

namespace {

//Maps the file and gives its bytes to read(data, size): false, and the reason in error, when the
//file cannot be opened, mapped or is empty, and what read returns otherwise. Running out of memory
//and the errors of the scratch and file layers are reasons too.
template<class Read>
bool readFile(const std::string &path, std::string &error, Read &&read) {
	MappedFile file;
	try {
		file.openReadOnly(path);
		if(file.size() == 0) {
			error = "the file is empty";
			return false;
		}
		if(file.size() > size_t(-1) / 2) {
			error = "the file is too large";
			return false;
		}
		const unsigned char *data = file.map(0, file.size());
		if(!data) {
			error = "could not read the file: " + file.lastError();
			return false;
		}
		return read(data, size_t(file.size()));
	} catch(const std::bad_alloc &) {
		error = "not enough memory to load the image";
	} catch(const Error &e) {
		error = e.what();
	}
	return false;
}

} //namespace

namespace {

//The image decode(data, size, image) gives from the bytes of the file, with its alpha as asked
template<class Decode>
Image loadWith(const std::string &path, std::string &error, ImageAlpha alpha, Decode &&decode) {
	Image image;
	if(!readFile(path, error, [&](const unsigned char *data, size_t size) { return decode(data, size, image); }))
		return Image();
	if(alpha == ImageAlpha::Drop)
		image.setOpaque();
	return image;
}

} //namespace

Image loadImage(const std::string &path, std::string &error, ImageAlpha alpha, const ImageDecoderRegistry &registry) {
	return loadWith(path, error, alpha, [&](const unsigned char *data, size_t size, Image &image) {
		return registry.decode(data, size, image, error);
	});
}

Image loadImage(const std::string &path, const ToneMap &toneMap, std::string &error, ImageAlpha alpha,
                const ImageDecoderRegistry &registry) {
	return loadWith(path, error, alpha, [&](const unsigned char *data, size_t size, Image &image) {
		return registry.decode(data, size, toneMap, image, error);
	});
}

namespace {

//Gives the rows of another sink an alpha of 255, each once it is written
class OpaqueRowSink: public RowSink {
public:
	explicit OpaqueRowSink(RowSink &sink): sink_(sink) {}
	bool begin(int width, int height, std::string &error) override {
		width_ = width;
		return sink_.begin(width, height, error);
	}
	uint32_t *row(int y) override {
		makeOpaque();
		written_ = sink_.row(y);
		return written_;
	}
	void end() override {
		makeOpaque();
		sink_.end();
	}

private:
	void makeOpaque() {
		if(written_)
			for(int x = 0; x < width_; x++)
				written_[x] |= Image::Opaque;
		written_ = nullptr;
	}

	RowSink &sink_;
	int width_ = 0;
	uint32_t *written_ = nullptr;
};

} //namespace

bool readImageRows(const std::string &path, const ToneMap &toneMap, RowSink &sink, std::string &error, ImageAlpha alpha,
                   const ImageDecoderRegistry &registry) {
	OpaqueRowSink opaque(sink);
	RowSink &target = alpha == ImageAlpha::Drop ? static_cast<RowSink &>(opaque) : sink;
	return readFile(path, error, [&](const unsigned char *data, size_t size) {
		return registry.decodeRows(data, size, toneMap, target, error);
	});
}

bool measureImage(const std::string &path, ImageCost &cost, const ImageDecoderRegistry &registry) {
	std::string ignored;
	return readFile(path, ignored, [&](const unsigned char *data, size_t size) {
		return registry.measure(data, size, cost);
	});
}

bool addWideSamples(const std::string &path, SampleHistogram &samples, const ImageDecoderRegistry &registry) {
	std::string ignored;
	return readFile(path, ignored, [&](const unsigned char *data, size_t size) {
		return registry.addWideSamples(data, size, samples);
	});
}

} //namespace
