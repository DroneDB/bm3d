
#include <algorithm>
#include <assert.h>
#include <filesystem>
#include <limits>
#include <math.h>
#include <set>
#include "../common/error.h"
#include "../common/pathutil.h"
#include "../io/image/image_decoder.h"
#include "../io/image/jpeg_codec.h"
#include "../io/image/webp_codec.h"
#include "texpyramid.h"

using namespace bm3d::detail;
using namespace std;

namespace {

//The texture of a material: its colors, opaque, or with the alpha that cuts it out (its own alpha,
//or that of a mask)
Image loadTexture(const LoadTexture &file, const ToneMap &toneMap) {
	std::string error;
	const bool ownAlpha = file.alphaFilename == file.filename;
	Image img = loadImage(file.filename, toneMap, error, ownAlpha ? ImageAlpha::Keep : ImageAlpha::Drop);
	if(img.isNull())
		throw bm3d::detail::Error("could not load texture: " + file.filename + ": " + error);
	if(file.isCutout() && !ownAlpha) {
		const Image mask = loadImage(file.alphaFilename, error, ImageAlpha::Keep);
		if(mask.isNull())
			throw bm3d::detail::Error("could not load the alpha texture: " + file.alphaFilename + ": " + error);
		img.setAlphaFrom(mask);
	}
	return img;
}

} //namespace

Tile Tile::of(Image image) {
	Tile tile;
	tile.width = image.width();
	tile.height = image.height();
	tile.pixels = TaskResult<Image>::ofValue(std::move(image));
	return tile;
}

void TileRead::addTasks(std::vector<TaskHandle> &into) const {
	std::set<const void *> seen;
	for(const TileUse &use: uses)
		if(!use.tile.pixels.isDone() && seen.insert(use.tile.pixels.identity()).second)
			into.push_back(use.tile.pixels);
}

uint64_t TileRead::tileBytes() const {
	uint64_t bytes = 0;
	for(const TileUse &use: uses)
		bytes += use.tile.bytes();
	return bytes;
}

Image TileRead::compose() const {
	Image image(width, height);
	for(const TileUse &use: uses)
		image.draw(use.x, use.y, use.tile.pixels.get(), use.sx, use.sy, use.w, use.h);
	return image;
}

void TexLevel::init(int t, TexAtlas* c, Image& texture, int _level = 0) {
	tex = t;
	level = _level;
	collection = c;
	int side = collection->side;

	width = texture.width();
	height = texture.height();

	tilew = (width-1)/side +1;
	tileh = (height-1)/side +1;

	for(int y = 0; y < tileh; y++) {
		for(int x = 0; x < tilew; x++) {
			int sx = x*side;
			int wx = (sx + side > width)? width - sx : side;
			int sy = y*side;
			int wy = (sy + side > height)? height - sy : side;
			int isy = height - (sy + wy);
			Image img = texture.copy(sx, isy, wx, wy).mirrored();
			collection->addImg(TexAtlas::Index(tex, level, x + y*tilew), img);
		}
	}
}

TileRead TexLevel::plan(int rx, int ry, int rw, int rh) {
	int side = collection->side;

	int sx = rx/side;
	int sy = ry/side;
	int ex = (rx + rw - 1)/side; //last pixel needed
	int ey = (ry + rh - 1)/side;

	TileRead read;
	read.width = rw;
	read.height = rh;

	for(int y = sy; y <= ey; y++) {
		for(int x = sx; x <= ex; x++) {
			int id = x + y * tilew;
			TexAtlas::Index index(tex, level, id);

			TileUse use;
			use.tile = collection->getTile(index);

			use.x = std::max(0, x*side - rx); //target
			use.y = std::max(0, y*side - ry);
			use.sx = std::max(0, rx - x*side); //origins
			use.sy = std::max(0, ry - y*side);
			use.w = std::min(rw - use.x, side - use.sx);
			use.h = std::min(rh - use.y, side - use.sy);

			assert(use.w > 0   && use.h > 0);
			assert(use.x >= 0 && use.y >= 0);
			assert(use.sx >= 0 && use.sy >= 0);
			assert(use.w <= rw);
			assert(use.h <= rh);
			read.uses.push_back(std::move(use));
		}
	}
	collection->pruneCache();
	return read;
}

Image TexLevel::read(int rx, int ry, int rw, int rh) {
	const TileRead read = plan(rx, ry, rw, rh);
	collection->waitFor(read);
	return read.compose();
}
//TODO could we speed up this process?
//in theory we should be able to process the file just once
//reading line by line and fill all the levels at the same time
//keep 2 lines in float for averaging, for each first line of tiles of each level.
//in qimage reader use setscaledcliprect
void TexLevel::build(TexLevel &parent, float scale) {
	int side = collection->side;
	tex = parent.tex;
	//at least a pixel: a texture keeps halving for as many levels as the model has
	width = std::max(1, int(floor(parent.width * scale)));
	height = std::max(1, int(floor(parent.height * scale)));

	tilew = 1 + (width-1)/side;
	tileh = 1 + (height-1)/side;

	int oside = (int)(side/scale);

	for(int y = 0; y < tileh; y++) {
		for(int x = 0; x < tilew; x++) {
			int w = (x*side + side > width)? width - x*side : side;
			int h = (y*side + side > height)? height - y*side : side;
			int sx = x*oside;
			int sy = y*oside;
			int sw = (sx + oside > parent.width) ? parent.width - sx: oside;
			int sh = (sy + oside > parent.height) ? parent.height - sy: oside;
			//the parent tiles are asked for here, in order, and made smaller by a task
			Tile tile = collection->makeTile(parent.plan(sx, sy, sw, sh), w, h,
			                                 [w, h](const Image &source) { return source.downscaled(w, h); });
			collection->addTile(TexAtlas::Index(tex, level, x + tilew*y), tile);
		}
	}
}



//Only level zero: each level above it is built when the builder reaches it, at the scale that
//level needs (see Builder::create).
void TexPyramid::init(int tex, TexAtlas *c, Image &texture) {
	collection = c;
	levels.resize(1);
	levels[0].init(tex, collection, texture, 0);
}

TileRead TexPyramid::plan(int level, int x, int y, int w, int h) {
	if(level < 0 || level >= (int)levels.size()) return TileRead();
	return levels[level].plan(x, y, w, h);
}

Image TexPyramid::read(int level, int x, int y, int w, int h) {
	if(level < 0 || level >= (int)levels.size()) return Image();
	return levels[level].read(x, y, w, h);
}

void TexPyramid::buildLevel(int level, float scale) {
	if(levels.size() > (size_t)level) return;
	if(levels.size() != (size_t)level)
		throw bm3d::detail::Error("texture atlas cannot skip levels when building");
	levels.resize(level + 1);
	TexLevel &texlevel = levels.back();
	texlevel.level = level;
	texlevel.collection = collection;
	texlevel.build(levels[level-1], scale);
}



OrderedExecutor &TexAtlas::workers() {
	if(executor)
		return *executor;
	if(!ownExecutor_)
		ownExecutor_.reset(new OrderedExecutor(1));
	return *ownExecutor_;
}

ByteBudget &TexAtlas::memory() {
	if(budget)
		return *budget;
	if(!ownBudget_)
		ownBudget_.reset(new ByteBudget(workers(), std::numeric_limits<uint64_t>::max()));
	return *ownBudget_;
}

void TexAtlas::addTextures(std::vector<Image>& textures) {
	pyramids.resize(textures.size());
	for(size_t i = 0; i < pyramids.size(); i++) {
		TexPyramid &py = pyramids[i];
		py.init(i, this, textures[i]);
	}
}

bool TexAtlas::addTextures(std::vector<LoadTexture> &textures, bm3d::detail::WorkProgress *progress) {
	//the size of each file, which is the work of reading it and tells how much memory its decoding takes; a
	//file that cannot be measured is left for the reading to refuse
	std::vector<uint64_t> bytes(textures.size(), 0);
	uint64_t total = 0;
	for(size_t i = 0; i < textures.size(); i++) {
		std::error_code error;
		const uint64_t size = std::filesystem::file_size(bm3d::detail::nativePath(textures[i].filename), error);
		bytes[i] = error ? 0 : size;
		total += bytes[i];
	}
	if(progress)
		progress->expect(2 * total);
	//the file whose reading is told next: each file is read twice (see below), so the count starts again
	size_t told = 0;
	const auto read = [&]() {
		if(progress)
			progress->advance(bytes[told]);
		told++;
	};

	OrderedExecutor &pool = workers();

	//The stretch of the samples wider than 8 bits: each file adds its samples on a thread of its own
	//and the histograms are put together in the order of the files
	SampleHistogram samples;
	{
		OrderedResults<SampleHistogram> counted(pool, [&](const SampleHistogram &one) {
			samples.add(one);
			read();
		});
		for(size_t i = 0; i < textures.size(); i++) {
			//the file is in memory while its samples are counted
			ByteBudget::Hold hold = memory().reserve(std::max<uint64_t>(bytes[i], 1));
			const std::string filename = textures[i].filename;
			counted.push(pool.submit([filename, hold]() {
				SampleHistogram one;
				addWideSamples(filename, one);
				return one;
			}));
			counted.commitReady();
		}
		counted.commitAll();
	}
	const ToneMap toneMap = ToneMap::stretch(samples);
	told = 0;

	//The textures are decoded on the threads and given to the pyramid in the order of the files, which
	//is the order that decides what the cache spills. The textures that are being decoded or wait for
	//their turn are held to what the build may keep in flight, and an eighth of the cache besides (a
	//texture that is decoded adds its tiles to the cache, which its pixels then leave), and to half the cache
	//at most (a thread of many does not make the decoding take the memory of the whole build); how much one takes is
	//not known until it is decoded, so it is estimated from its file (an image takes at least
	//four times its file), from the largest one decoded so far, and from the least a texture takes.
	//the least a texture is taken to need before one has been decoded (a square of 4096 pixels)
	const uint64_t kLeastTextureBytes = uint64_t(64) << 20;
	const uint64_t inFlight = std::min(memory().limit() > std::numeric_limits<uint64_t>::max() - cache_max / 8
	                                       ? std::numeric_limits<uint64_t>::max() : memory().limit() + cache_max / 8,
	                                   cache_max / 2);
	pyramids.resize(textures.size());
	std::vector<uint64_t> estimates(textures.size(), 0);
	uint64_t waiting = 0;
	uint64_t largest = 0;
	size_t committed = 0;
	OrderedResults<Image> decoded(pool, [&](const Image &decodedImage) {
		const size_t i = committed++;
		waiting -= estimates[i];
		largest = std::max(largest, decodedImage.byteCount());
		//the kd-tree weighs each triangle by the texels it covers, from these sizes: left at 0 every
		//triangle weighs nothing and the nodes are cut by triangle count alone, however much texture
		//they hold
		textures[i].width = uint32_t(decodedImage.width());
		textures[i].height = uint32_t(decodedImage.height());
		Image image = decodedImage;
		pyramids[i].init(int(i), this, image);
		read();
	});
	for(size_t i = 0; i < textures.size(); i++) {
		const uint64_t estimate = std::max(std::max(bytes[i] * 4, largest), kLeastTextureBytes);
		while(decoded.pending() > 0 && waiting + estimate > inFlight)
			decoded.commitOne();
		estimates[i] = estimate;
		waiting += estimate;
		const LoadTexture file = textures[i];
		decoded.push(pool.submit([file, toneMap]() { return loadTexture(file, toneMap); }));
		decoded.commitReady();
	}
	decoded.commitAll();
	return true;
}

TileRead TexAtlas::plan(int tex, int level, int x, int y, int w, int h) {
	if(tex < 0 || tex >= (int)pyramids.size()) return TileRead();
	return pyramids[tex].plan(level, x, y, w, h);
}

Image TexAtlas::read(int tex, int level, int x, int y, int w, int h) {
	if(tex < 0 || tex >= (int)pyramids.size()) return Image();
	return pyramids[tex].read(level, x, y, w, h);
}

void TexAtlas::waitFor(const TileRead &read) {
	std::vector<TaskHandle> tasks;
	read.addTasks(tasks);
	workers().waitAll(tasks);
}

void TexAtlas::addImg(Index index, Image img) {
	addTile(index, Tile::of(std::move(img)));
}

void TexAtlas::addTile(Index index, Tile tile) {
	auto existing = ram.find(index);
	if(existing != ram.end()) {
		cache_size -= existing->second.tile.bytes();
		cache_size += tile.bytes();
		existing->second.tile = std::move(tile);
		lru_list.splice(lru_list.begin(), lru_list, existing->second.lru);
	} else {
		cache_size += tile.bytes();
		lru_list.push_front(index);
		RamData d(std::move(tile));
		d.lru = lru_list.begin();
		ram[index] = std::move(d);
	}
	pruneCacheLocked();
}

Tile TexAtlas::getTile(Index index) {
	const auto it = ram.find(index);
	if(it != ram.end()) {
		//mark most-recently-used
		lru_list.splice(lru_list.begin(), lru_list, it->second.lru);
		return it->second.tile;
	}

	//cache miss, load from disk: the bytes that were written when the tile was spilled, never the
	//pixels it had, which the tasks that read it before it was spilled still hold
	const auto dt = disk.find(index);
	if(dt == disk.end())
		throw bm3d::detail::Error("unespected missing image in disk and ram");
	Tile tile = readBack(dt->second);
	addTile(index, tile);
	return tile;
}

Tile TexAtlas::readBack(const DiskData &spilled) {
	Tile tile;
	tile.width = int(spilled.w);
	tile.height = int(spilled.h);
	const ByteBudget::Hold hold = memory().reserve(tile.bytes());
	ScratchFile *file = &storage;
	std::mutex *lock = &storage_lock;
	BuildProfile *profiling = profile;
	const TaskResult<SpilledTile> where = spilled.spilled;
	const uint32_t w = spilled.w, h = spilled.h;
	tile.pixels = workers().submit([=]() -> Image {
		(void)hold;
		const SpilledTile &spilledTile = where.get();
		std::vector<unsigned char> bytes(spilledTile.size);
		{
			std::lock_guard<std::mutex> locker(*lock);
			file->read(spilledTile.offset, bytes.data(), bytes.size());
		}

		ProfileScope decoding(profiling, ProfilePhase::TileDecode);
		std::string error;
		Image img;
		const bool decoded = spilledTile.lossless ? bm3d::detail::WebpDecoder().decode(bytes.data(), bytes.size(), img, error)
		                                          : bm3d::detail::JpegDecoder().decode(bytes.data(), bytes.size(), img, error);
		if(!decoded || uint32_t(img.width()) != w || uint32_t(img.height()) != h)
			throw bm3d::detail::Error("could not read back a texture tile: " + error);
		return img;
	}, {where});
	return tile;
}

TaskResult<TexAtlas::SpilledTile> TexAtlas::spill(const Tile &tile) {
	if(!storage.isOpen())
		storage.create(storage_prefix.empty() ? joinPath(temporaryDirectory(), "bm3d_textures") : storage_prefix);
	const ByteBudget::Hold hold = memory().reserve(tile.bytes());
	ScratchFile *file = &storage;
	std::mutex *lock = &storage_lock;
	BuildProfile *profiling = profile;
	const int jpegQuality = quality;
	const TaskResult<Image> pixels = tile.pixels;
	return workers().submit([=]() -> SpilledTile {
		(void)hold;
		ProfileScope spilling(profiling, ProfilePhase::TileSpill);
		const Image &image = pixels.get();
		SpilledTile spilledTile;
		spilledTile.lossless = !image.isOpaque();
		const std::vector<unsigned char> bytes = spilledTile.lossless ? WebpEncoder::lossless().encode(image)
		                                                              : JpegEncoder(jpegQuality).encode(image);
		std::lock_guard<std::mutex> locker(*lock);
		spilledTile.offset = file->append(bytes.data(), bytes.size());
		spilledTile.size = bytes.size();
		return spilledTile;
	}, {pixels});
}

Tile TexAtlas::makeTile(TileRead read, int tileWidth, int tileHeight, std::function<Image(const Image &)> make) {
	std::vector<TaskHandle> after;
	read.addTasks(after);
	//the tiles it reads stay in memory until it is done, and it draws them in a rectangle and makes that smaller
	const uint64_t bytes = read.tileBytes() + uint64_t(4) * read.width * read.height + uint64_t(4) * tileWidth * tileHeight;
	const ByteBudget::Hold hold = memory().reserve(bytes);
	Tile tile;
	tile.width = tileWidth;
	tile.height = tileHeight;
	tile.pixels = workers().submit([read = std::move(read), make = std::move(make), hold]() -> Image {
		return make(read.compose());
	}, after);
	return tile;
}

void TexAtlas::buildLevel(int level, float scale) {
	if(!pyramids.size()) return;
	for(auto &py: pyramids)
		py.buildLevel(level, scale);
}

//do not store it in temporary file, we are throwing away this level.
void TexAtlas::flush(int level) {
	for (auto it = ram.cbegin(); it != ram.cend();) {
		if (it->first.level == level) {
			cache_size -= it->second.tile.bytes();
			lru_list.erase(it->second.lru);
			it = ram.erase(it);
		} else
			++it;
	}
}

void TexAtlas::pruneCache() {
	pruneCacheLocked();
}

void TexAtlas::pruneCacheLocked() {
	while(cache_size > cache_max && !lru_list.empty()) {
		Index index = lru_list.back();
		auto it = ram.find(index);
		if(it == ram.end()) {
			//should not happen, keep LRU consistent
			lru_list.pop_back();
			continue;
		}
		cache_size -= it->second.tile.bytes();
		if(disk.find(index) == disk.end()) {
			DiskData d;
			d.w = it->second.tile.width;
			d.h = it->second.tile.height;
			//the pixels the tile has now are encoded, whether a task that reads the tile has them
			//yet or not: the tile stays alive for as long as that task needs it
			d.spilled = spill(it->second.tile);
			disk[index] = d;
		}
		ram.erase(it);
		lru_list.pop_back();
	}
}
