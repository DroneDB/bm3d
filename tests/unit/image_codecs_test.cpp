// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The image decoders are chosen by the first bytes of the data, not by the name of the file, and the
// encoders are interchangeable behind one interface. The decoders themselves are tested with real
// pictures of every format through the builder (tests/integration).

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "build/texpyramid.h"
#include "common/error.h"
#include "io/image/image_decoder.h"
#include "io/image/image_encoder.h"
#include "io/image/jpeg_codec.h"
#include "io/image/png_decoder.h"
#include "io/image/stb_decoder.h"
#include "io/image/tiff_decoder.h"
#include "io/image/webp_codec.h"
#include "model_files.h"
#include "pictures.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;
using namespace bm3dtest;

// A decoder that takes the data starting with `magic` and makes a 1x1 image of `color`
class FakeDecoder : public ImageDecoder {
public:
    FakeDecoder(std::string magic, uint32_t color) : magic_(std::move(magic)), color_(color) {}
    bool matches(const unsigned char* data, size_t size) const override {
        return size >= magic_.size() && std::memcmp(data, magic_.data(), magic_.size()) == 0;
    }
    bool decode(const unsigned char*, size_t, Image& image, std::string&) const override {
        image = Image(1, 1);
        image.fill(color_);
        return true;
    }
    bool measure(const unsigned char*, size_t, ImageCost& cost) const override {
        cost.pixels = 4;
        return true;
    }

private:
    std::string magic_;
    uint32_t color_;
};

const unsigned char* bytes(const std::string& text) {
    return reinterpret_cast<const unsigned char*>(text.data());
}

Image gradient(int width, int height) {
    Image image(width, height);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            image.scanLine(y)[x] = Image::rgb(x * 255 / width, y * 255 / height, 100);
    return image;
}

TEST(ImageDecoderRegistry, theDecoderIsChosenByTheFirstBytes) {
    ImageDecoderRegistry registry;
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("AAA", Image::rgb(1, 0, 0))));
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("BBB", Image::rgb(0, 2, 0))));
    Image image;
    std::string error;
    const std::string b = "BBB and the rest";
    ASSERT_TRUE(registry.decode(bytes(b), b.size(), image, error)) << error;
    EXPECT_EQ(image.scanLine(0)[0], Image::rgb(0, 2, 0));
    const std::string a = "AAA";
    ASSERT_TRUE(registry.decode(bytes(a), a.size(), image, error)) << error;
    EXPECT_EQ(image.scanLine(0)[0], Image::rgb(1, 0, 0));
}

TEST(ImageDecoderRegistry, whenTwoDecodersMatchTheFirstAddedReadsTheData) {
    ImageDecoderRegistry registry;
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("AA", Image::rgb(1, 0, 0))));
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("AAA", Image::rgb(0, 2, 0))));
    Image image;
    std::string error;
    const std::string a = "AAAA";
    ASSERT_TRUE(registry.decode(bytes(a), a.size(), image, error));
    EXPECT_EQ(image.scanLine(0)[0], Image::rgb(1, 0, 0));
}

TEST(ImageDecoderRegistry, dataNoDecoderMatchesIsAnUnknownFormat) {
    ImageDecoderRegistry registry;
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("AAA", 0)));
    Image image;
    std::string error;
    const std::string other = "something else";
    EXPECT_EQ(registry.find(bytes(other), other.size()), nullptr);
    EXPECT_FALSE(registry.decode(bytes(other), other.size(), image, error));
    EXPECT_EQ(error, "unknown image format");
    EXPECT_FALSE(registry.decode(nullptr, 0, image, error));
}

TEST(ImageDecoderRegistry, theStandardRegistryTellsTheFormatsByTheirSignature) {
    const ImageDecoderRegistry& registry = ImageDecoderRegistry::standard();
    const std::vector<unsigned char> jpeg = JpegEncoder(90).encode(gradient(16, 16));
    const std::vector<unsigned char> webp = WebpEncoder(90).encode(gradient(16, 16));
    EXPECT_NE(dynamic_cast<const JpegDecoder*>(registry.find(jpeg.data(), jpeg.size())), nullptr);
    EXPECT_NE(dynamic_cast<const WebpDecoder*>(registry.find(webp.data(), webp.size())), nullptr);
    for (const char* tiff : {"II*\0", "MM\0*", "II+\0", "MM\0+"})
        EXPECT_NE(dynamic_cast<const TiffDecoder*>(registry.find(bytes(std::string(tiff, 4)), 4)), nullptr);
    const std::string png = "\x89PNG\r\n\x1a\n";
    EXPECT_NE(dynamic_cast<const PngDecoder*>(registry.find(bytes(png), png.size())), nullptr);
    // BMP, GIF and TGA, and whatever else, are stb's
    const std::string unknown = "not an image";
    EXPECT_NE(dynamic_cast<const StbDecoder*>(registry.find(bytes(unknown), unknown.size())), nullptr);
}

TEST(ImageDecoderRegistry, aFormatWithoutWideSamplesAddsNoneAndDecodesTheSameWithAToneMap) {
    ImageDecoderRegistry registry;
    registry.add(std::unique_ptr<ImageDecoder>(new FakeDecoder("AAA", Image::rgb(1, 2, 3))));
    const std::string a = "AAA";
    SampleHistogram samples;
    EXPECT_FALSE(registry.addWideSamples(bytes(a), a.size(), samples));
    EXPECT_EQ(samples.count(), 0u);
    Image image;
    std::string error;
    ASSERT_TRUE(registry.decode(bytes(a), a.size(), ToneMap(10, 20), image, error)) << error;
    EXPECT_EQ(image.scanLine(0)[0], Image::rgb(1, 2, 3));
    const std::string other = "BBB";
    EXPECT_FALSE(registry.addWideSamples(bytes(other), other.size(), samples));
    EXPECT_FALSE(registry.decode(bytes(other), other.size(), ToneMap(), image, error));
    EXPECT_EQ(error, "unknown image format");
}

TEST(ImageDecoderRegistry, aRiffFileThatIsNotWebpIsNotWebp) {
    const std::string wave = std::string("RIFF\0\0\0\0WAVE", 12);
    EXPECT_FALSE(WebpDecoder().matches(bytes(wave), wave.size()));
    EXPECT_FALSE(JpegDecoder().matches(bytes(wave), wave.size()));
}

TEST(ImageDecoderRegistry, whatTheEncodersWriteIsReadBackByTheStandardRegistry) {
    const ImageDecoderRegistry& registry = ImageDecoderRegistry::standard();
    const Image source = gradient(32, 24);
    for (const std::unique_ptr<ImageEncoder>& encoder :
         {std::unique_ptr<ImageEncoder>(new JpegEncoder(95)), std::unique_ptr<ImageEncoder>(new WebpEncoder(95))}) {
        const std::vector<unsigned char> data = encoder->encode(source);
        Image back;
        std::string error;
        ASSERT_TRUE(registry.decode(data.data(), data.size(), back, error)) << error;
        EXPECT_EQ(back.width(), 32);
        EXPECT_EQ(back.height(), 24);
    }
}

// What the header of a file says that reading it takes
ImageCost costOf(const fs::path& file) {
    ImageCost cost;
    EXPECT_TRUE(measureImage(pathToUtf8(file), cost)) << file;
    return cost;
}

TEST(ImageCost, thePixelsOfEveryFormatAreKnownFromItsHeader) {
    TempDir dir;
    const Raster raster = makeRaster(70, 50, 3, [](int band, int x, int y) { return double((x * 3 + y * 5 + band) % 256); });
    std::vector<fs::path> files = {dir.file("t.jpg"), dir.file("t.png"), dir.file("t.bmp"), dir.file("t.webp"), dir.file("t16.png")};
    writeJpeg(files[0], raster);
    writePng(files[1], raster);
    writeBmp(files[2], raster);
    writeWebp(files[3], raster);
    writeRgb16Png(files[4], 70, 50, std::vector<uint16_t>(70 * 50 * 3, 1000));
#ifdef BM3D_WITH_TIFF
    files.push_back(dir.file("t.tif"));
    writeTiff(files.back(), raster);
#endif
    for (const fs::path& file : files) {
        std::string error;
        const Image image = loadImage(pathToUtf8(file), error);
        ASSERT_FALSE(image.isNull()) << file << ": " << error;
        EXPECT_EQ(costOf(file).width, uint64_t(image.width())) << file;
        EXPECT_EQ(costOf(file).height, uint64_t(image.height())) << file;
        EXPECT_EQ(costOf(file).pixels, image.byteCount()) << file;
        EXPECT_EQ(costOf(file).samples, 0u) << file << " has no samples wider than 8 bits to count";
    }
}

TEST(ImageCost, whatADecoderKeepsBesidesThePixelsIsCounted) {
    TempDir dir;
    const uint64_t pixels = 64 * 48;
    const Raster raster = makeRaster(64, 48, 3, [](int, int x, int y) { return double((x + y) % 256); });
    // libpng keeps three rows of samples, of 16 bits for a file of 16, and an interlaced image whole
    writePng(dir.file("t.png"), raster);
    EXPECT_EQ(costOf(dir.file("t.png")).decoding, 3 * 64 * 4u);
    EXPECT_TRUE(costOf(dir.file("t.png")).inRows);
    writeRgb16Png(dir.file("t16.png"), 64, 48, std::vector<uint16_t>(64 * 48 * 3, 1000));
    EXPECT_EQ(costOf(dir.file("t16.png")).decoding, 3 * 64 * 8u);
    PngSpec interlaced;
    interlaced.width = 64;
    interlaced.height = 48;
    interlaced.interlaced = true;
    writeRawPng(dir.file("interlaced.png"), interlaced, std::vector<uint8_t>(64 * 48, 7));
    EXPECT_EQ(costOf(dir.file("interlaced.png")).decoding, (48 + 2) * 64 * 4u);
    EXPECT_FALSE(costOf(dir.file("interlaced.png")).inRows);
    // a JPEG in one scan needs a few rows, one in several the coefficients of the whole picture: with the
    // chroma at half the size, one and a half of two bytes for each pixel
    Image image(64, 48);
    image.fill(Image::rgb(10, 200, 30));
    for (bool progressive : {false, true}) {
        const std::vector<unsigned char> jpeg = JpegEncoder(90, false, progressive).encode(image);
        ImageCost cost;
        ASSERT_TRUE(ImageDecoderRegistry::standard().measure(jpeg.data(), jpeg.size(), cost));
        EXPECT_EQ(cost.pixels, 4 * pixels);
        EXPECT_EQ(cost.decoding, progressive ? 3 * pixels : 0u);
    }
    // a lossless WebP is decoded whole
    writeWebp(dir.file("t.webp"), raster);
    EXPECT_EQ(costOf(dir.file("t.webp")).decoding, 4 * pixels);
}

#ifdef BM3D_WITH_TIFF
TEST(ImageCost, theStripThatCountingTheSamplesOfATiffDecodesIsCounted) {
    TempDir dir;
    TiffSpec spec;
    spec.width = 64;
    spec.height = 48;
    const std::vector<double> samples(64 * 48, 700);
    // one strip, compressed: the whole picture
    writeRawTiff(dir.file("strip.tif"), spec, samples);
    EXPECT_EQ(costOf(dir.file("strip.tif")).samples, 64u * 48 * 2);
    EXPECT_EQ(costOf(dir.file("strip.tif")).decoding, 64u * 48 * 2);
    EXPECT_EQ(costOf(dir.file("strip.tif")).pixels, 64u * 48 * 4);
    spec.rowsPerStrip = 8;
    writeRawTiff(dir.file("strips.tif"), spec, samples);
    EXPECT_EQ(costOf(dir.file("strips.tif")).samples, 64u * 8 * 2);
    spec.tileSide = 16;
    writeRawTiff(dir.file("tiles.tif"), spec, samples);
    EXPECT_EQ(costOf(dir.file("tiles.tif")).samples, 16u * 16 * 2);
}
#endif

TEST(ImageCost, aFileWhoseHeaderCannotBeReadHasNone) {
    TempDir dir;
    ImageCost cost;
    EXPECT_FALSE(measureImage(pathToUtf8(dir.file("missing.png")), cost));
    const std::string starts[] = {"not an image", "\xff\xd8\xff\xe0 cut", "\x89PNG\r\n\x1a\n cut", "RIFF....WEBP", std::string("II*\0", 4)};
    for (const std::string& start : starts) {
        writeBinaryFile(dir.file("damaged"), start);
        EXPECT_FALSE(measureImage(pathToUtf8(dir.file("damaged")), cost)) << start;
    }
}

TEST(ImageCost, aSizeThatIsTooLargeToCountIsMoreThanAnyMemory) {
    EXPECT_EQ(sampleBytes(100, 10, 4), 4000u);
    EXPECT_EQ(sampleBytes(0, 10, 4), 0u);
    const uint64_t most = sampleBytes(0x7fffffffu, 0x7fffffffu, 16);
    EXPECT_EQ(most, uint64_t(1) << 60);
    EXPECT_EQ(sampleBytes(~uint64_t(0), ~uint64_t(0), 4), most);
}

// A side of 65536 pixels is read, one more is not: whole or in rows, and before the pixels are made
TEST(ImageDecoding, aTextureWithASideLongerThanTheLongestIsRefused) {
    TempDir dir;
    struct Case {
        int width, height;
        bool read;
    };
    const Case cases[] = {{65536, 1, true}, {1, 65536, true}, {65537, 1, false}, {1, 65537, false}};
    for (const Case& c : cases) {
        std::vector<fs::path> files = {dir.file("t.png")};
        PngSpec png;
        png.width = c.width;
        png.height = c.height;
        writeRawPng(files[0], png, std::vector<uint8_t>(size_t(c.width) * size_t(c.height), 90));
#ifdef BM3D_WITH_TIFF
        files.push_back(dir.file("t.tif"));
        TiffSpec tiff;
        tiff.width = c.width;
        tiff.height = c.height;
        tiff.bitsPerSample = 8;
        tiff.samplesPerPixel = 3;
        writeRawTiff(files[1], tiff, std::vector<double>(size_t(c.width) * size_t(c.height) * 3, 90));
#endif
        for (const fs::path& file : files) {
            const std::string at = pathToUtf8(file) + " of " + std::to_string(c.width) + " x " + std::to_string(c.height);
            std::string error;
            const Image image = loadImage(pathToUtf8(file), error);
            EXPECT_EQ(image.isNull(), !c.read) << at << ": " << error;
            TexAtlas atlas;
            atlas.pyramids.resize(1);
            TileRowSink rows(atlas.pyramids[0], 0, &atlas);
            std::string rowsError;
            EXPECT_EQ(readImageRows(pathToUtf8(file), ToneMap(), rows, rowsError), c.read) << at << ": " << rowsError;
            if (!c.read) {
                EXPECT_NE(error.find("at most 65536"), std::string::npos) << at << ": " << error;
                EXPECT_EQ(rowsError, error) << at;
            }
        }
    }
}

TEST(ImageEncoder, anImageThatIsNullIsRefused) {
    EXPECT_THROW(WebpEncoder(90).encode(Image()), Error);
    EXPECT_THROW(JpegEncoder(90).encode(Image()), Error);
}

TEST(ImageEncoder, theWebpQualityChangesTheSizeAndAnOutOfRangeOneIsBroughtIn) {
    const Image source = gradient(64, 64);
    const size_t low = WebpEncoder(10).encode(source).size();
    const size_t high = WebpEncoder(100).encode(source).size();
    EXPECT_LT(low, high);
    EXPECT_EQ(WebpEncoder(1000).encode(source), WebpEncoder(100).encode(source));
    EXPECT_EQ(WebpEncoder(-5).encode(source), WebpEncoder(0).encode(source));
}

}  // namespace
