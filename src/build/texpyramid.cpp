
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
#include "build_workers.h"
#include "texpyramid.h"

using namespace bm3d::detail;
using namespace std;

namespace {

//What is read of the file of a texture: its alpha when the alpha that cuts it out is its own
ImageAlpha alphaOf(const LoadTexture &file) {
	return file.alphaFilename == file.filename ? ImageAlpha::Keep : ImageAlpha::Drop;
}

bm3d::detail::Error unreadable(const LoadTexture &file, const std::string &error) {
	return bm3d::detail::Error("could not load texture: " + file.filename + ": " + error);
}

//The texture of a material: its colors, opaque, or with the alpha that cuts it out (its own alpha,
//or that of a mask)
Image loadTexture(const LoadTexture &file, const ToneMap &toneMap) {
	std::string error;
	Image img = loadImage(file.filename, toneMap, error, alphaOf(file));
	if(img.isNull())
		throw unreadable(file, error);
	if(file.hasMask()) {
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

void Tile::addTask(std::set<const void *> &seen, std::vector<TaskHandle> &into) const {
	if((!pixels.isDone() || pixels.failed()) && seen.insert(pixels.identity()).second)
		into.push_back(pixels);
}

void TileRead::addTasks(std::vector<TaskHandle> &into) const {
	std::set<const void *> seen;
	for(const TileUse &use: uses)
		use.tile.addTask(seen, into);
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

void TexLevel::start(int t, TexAtlas *c, int w, int h, int _level) {
	tex = t;
	level = _level;
	collection = c;
	width = w;
	height = h;
	int side = collection->side;
	tilew = (width-1)/side +1;
	tileh = (height-1)/side +1;
}

int TexLevel::tileRowHeight(int y) const {
	const int side = collection->side;
	return std::min(side, height - y*side);
}

//the rows of tiles count from the bottom of the texture, which is the top of its file
int TexLevel::tileRowTop(int y) const {
	return height - (y*collection->side + tileRowHeight(y));
}

void TexLevel::addRows(const Image &rows, int top) {
	int side = collection->side;
	for(int y = 0; y < tileh; y++) {
		const int isy = tileRowTop(y);
		const int wy = tileRowHeight(y);
		if(isy < top || isy + wy > top + rows.height())
			continue;
		for(int x = 0; x < tilew; x++) {
			int sx = x*side;
			int wx = (sx + side > width)? width - sx : side;
			Image img = rows.copy(sx, isy - top, wx, wy).mirrored();
			collection->addImg(TexAtlas::Index(tex, level, x + y*tilew), img);
		}
	}
}

void TexLevel::init(int t, TexAtlas* c, Image& texture, int _level = 0) {
	start(t, c, texture.width(), texture.height(), _level);
	addRows(texture, 0);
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

TexLevel &TexPyramid::start(int tex, TexAtlas *c, int width, int height) {
	collection = c;
	levels.resize(1);
	levels[0].start(tex, collection, width, height, 0);
	return levels[0];
}

bool TileRowSink::begin(int width, int height, std::string &error) {
	if(!textureSizeAllowed(uint64_t(std::max(width, 0)), uint64_t(std::max(height, 0)), error))
		return false;
	level_ = &pyramid_.start(tex_, atlas_, width, height);
	startRow(level_->tileh - 1);
	return true;
}

uint32_t *TileRowSink::row(int y) {
	if(y >= top_ + rows_.height()) {
		flush();
		startRow(tileRow_ - 1);
	}
	return rows_.scanLine(y - top_);
}

void TileRowSink::end() {
	flush();
}

void TileRowSink::startRow(int tileRow) {
	tileRow_ = tileRow;
	top_ = level_->tileRowTop(tileRow);
	rows_ = Image(level_->width, level_->tileRowHeight(tileRow));
}

void TileRowSink::flush() {
	if(rows_.isNull())
		return;
	level_->addRows(rows_, top_);
	rows_ = Image();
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

TexAtlas::TextureCost TexAtlas::costOf(const LoadTexture &texture) {
	//a file that cannot be measured is left for the reading to refuse
	const auto sizeOf = [](const std::string &filename) -> uint64_t {
		std::error_code error;
		const uint64_t size = std::filesystem::file_size(bm3d::detail::nativePath(filename), error);
		return error ? 0 : size;
	};
	TextureCost cost;
	cost.file = sizeOf(texture.filename);
	ImageCost image;
	if(measureImage(texture.filename, image)) {
		cost.pixels = image.pixels;
		cost.decoding = image.decoding;
		cost.samples = image.samples;
	}
	cost.decoding += cost.file;
	if(texture.hasMask()) {
		//the mask is decoded, pixels and all, when the pixels of the texture are there
		ImageCost mask;
		if(measureImage(texture.alphaFilename, mask))
			cost.decoding = std::max(cost.decoding, sizeOf(texture.alphaFilename) + mask.pixels + mask.decoding);
	}
	return cost;
}

bool TexAtlas::addTextures(std::vector<LoadTexture> &textures, bm3d::detail::WorkProgress *progress) {
	std::vector<TextureCost> costs;
	uint64_t total = 0;
	for(const LoadTexture &texture: textures) {
		costs.push_back(costOf(texture));
		total += costs.back().file;
	}
	if(progress)
		progress->expect(2 * total);
	//the file whose reading is told next: each file is read twice, so the count starts again
	size_t next = 0;
	const std::function<void()> told = [&]() {
		if(progress)
			progress->advance(costs[next % costs.size()].file);
		next++;
	};
	const ToneMap toneMap = ToneMap::stretch(countSamples(textures, costs, told));
	decodeTextures(textures, costs, toneMap, told);
	checkSpills();
	return true;
}

//The samples wider than 8 bits: each file that has some adds them on a thread of its own, and the
//histograms are put together in the order of the files
SampleHistogram TexAtlas::countSamples(const std::vector<LoadTexture> &textures, const std::vector<TextureCost> &costs,
                                       const std::function<void()> &told) {
	using Counted = std::shared_ptr<const SampleHistogram>;
	SampleHistogram samples;
	OrderedResults<Counted> counted(workers(), [&](const Counted &one) {
		if(one)
			samples.add(*one);
		told();
	});
	//a file is counted in two, so that one that fails half way adds nothing
	const uint64_t histogram = SampleHistogram::kBytes;
	for(size_t i = 0; i < textures.size(); i++) {
		if(costs[i].samples == 0) {
			counted.push(TaskResult<Counted>::ofValue(nullptr));
		} else {
			//the histograms wait for their turn, and are many when a model has many small textures
			counted.makeRoom([&](uint64_t waiting) { return waiting + histogram <= memory().limit() / 4; });
			const ByteBudget::Hold hold = memory().reserve(costs[i].file + costs[i].samples + 2 * histogram);
			const std::string filename = textures[i].filename;
			counted.push(workers().submit([filename, hold]() -> Counted {
				const auto one = std::make_shared<SampleHistogram>();
				addWideSamples(filename, *one);
				return one;
			}), histogram);
		}
		counted.commitReady();
	}
	counted.commitAll();
	return samples;
}

//The textures whose headers say that they take far more than the others do. What a header says is only known
//to be true when the texture is decoded: one of them is decoded with no other in flight, and does not count
//in what the others may take together.
std::vector<bool> TexAtlas::outsizedTextures(const std::vector<TextureCost> &costs) const {
	const uint64_t kFarMore = 16;
	std::vector<uint64_t> sorted;
	for(const TextureCost &cost: costs)
		sorted.push_back(cost.pixels + cost.decoding);
	std::sort(sorted.begin(), sorted.end());
	const uint64_t median = sorted.empty() ? 0 : sorted[sorted.size() / 2];
	//with a texture that is no larger than what a thread may hold anyway there is nothing to gain
	const uint64_t usual = std::max(std::min(std::min(median, cache_max) * kFarMore, cache_max), BuildWorkers::kBytesPerThread);
	std::vector<bool> outsized;
	for(const TextureCost &cost: costs)
		outsized.push_back(cost.pixels + cost.decoding > usual);
	return outsized;
}

//The textures are decoded on the threads and given to the pyramid in the order of the files, which is
//the order that decides what the cache spills
void TexAtlas::decodeTextures(std::vector<LoadTexture> &textures, const std::vector<TextureCost> &costs,
                              const ToneMap &toneMap, const std::function<void()> &told) {
	//What one thread takes at most: the textures that are in the cache, up to its size, and the one it decodes,
	//whose tiles then go to the cache while its pixels are still there
	uint64_t serial = 0, cached = 0, largest = 0;
	const std::vector<bool> outsized = outsizedTextures(costs);
	for(size_t i = 0; i < costs.size(); i++) {
		const TextureCost &cost = costs[i];
		if(outsized[i])
			continue;
		const uint64_t before = cached;
		cached = std::min(cached + cost.pixels, cache_max);
		serial = std::max(serial, std::max(before + cost.decoding, cached) + cost.pixels);
		largest = std::max(largest, cost.pixels);
	}
	//An eighth more, and the limit of the budget, of which the tiles that are spilled meanwhile have a share
	//(what the threads are encoding and as much again waits for them): the tiles are small, and the textures
	//are what the threads would otherwise wait for
	const uint64_t budgetLimit = memory().limit();
	const uint64_t spillLimit = std::min(budgetLimit, uint64_t(2 * workers().threads()) * sampleBytes(side, side, sizeof(uint32_t)));
	const ByteBudget::Lowered lowered(memory(), std::min(spillLimit, budgetLimit / 2));
	readingLimit = serial + serial / 8;
	if(budgetLimit < std::numeric_limits<uint64_t>::max() - readingLimit)
		readingLimit += budgetLimit - memory().limit();
	//what the decoders hold besides the pixels
	ByteBudget decoders(workers(), std::numeric_limits<uint64_t>::max());

	pyramids.resize(textures.size());
	size_t committed = 0;
	OrderedResults<Image> decoded(workers(), [&](const Image &decodedImage) {
		const size_t i = committed++;
		//the kd-tree weighs each triangle by the texels it covers, from these sizes: left at 0 every
		//triangle weighs nothing and the nodes are cut by triangle count alone, however much texture
		//they hold
		textures[i].width = uint32_t(decodedImage.width());
		textures[i].height = uint32_t(decodedImage.height());
		Image image = decodedImage;
		pyramids[i].init(int(i), this, image);
		told();
	});
	for(size_t i = 0; i < textures.size(); i++) {
		//one that is read alone is read on this thread, after the others before it, and is never whole in
		//memory; a mask is read whole, at the size of the texture
		if(outsized[i] && !textures[i].hasMask()) {
			decoded.commitAll();
			readInRows(textures[i], int(i), toneMap);
			committed++;
			told();
			continue;
		}
		const uint64_t bytes = costs[i].pixels + costs[i].decoding;
		//what the cache, the textures in flight and their decoders take, and what the cache grows by when
		//the next one gives it its tiles
		const auto taken = [&](uint64_t waiting) {
			const uint64_t growth = std::min(largest, cache_max - std::min(cache_size, cache_max));
			return cache_size + growth + waiting + decoders.inUse();
		};
		decoded.makeRoom([&](uint64_t waiting) {
			return !outsized[i] && bytes <= readingLimit && taken(waiting) <= readingLimit - bytes;
		});
		if(!outsized[i])
			readingPeak = std::max(readingPeak, taken(decoded.bytes()) + bytes);
		const ByteBudget::Hold hold = decoders.reserve(costs[i].decoding);
		const LoadTexture file = textures[i];
		decoded.push(workers().submit([file, toneMap, hold]() { return loadTexture(file, toneMap); }), costs[i].pixels);
		decoded.commitReady();
	}
	decoded.commitAll();
}

void TexAtlas::readInRows(LoadTexture &texture, int tex, const ToneMap &toneMap) {
	TileRowSink sink(pyramids[size_t(tex)], tex, this);
	std::string error;
	if(!readImageRows(texture.filename, toneMap, sink, error, alphaOf(texture)))
		throw unreadable(texture, error);
	//the kd-tree weighs the triangles by these (see decodeTextures)
	texture.width = uint32_t(width(tex, 0));
	texture.height = uint32_t(height(tex, 0));
}

TileRead TexAtlas::plan(int tex, int level, int x, int y, int w, int h) {
	if(tex < 0 || tex >= (int)pyramids.size()) return TileRead();
	return pyramids[tex].plan(level, x, y, w, h);
}

Image TexAtlas::read(int tex, int level, int x, int y, int w, int h) {
	if(tex < 0 || tex >= (int)pyramids.size()) return Image();
	return pyramids[tex].read(level, x, y, w, h);
}

TexAtlas::Index TexAtlas::tileIndex(int tex, int level, int x, int y) const {
	const int tilesAcross = (width(tex, level) - 1) / side + 1;
	return Index(tex, level, x / side + y / side * tilesAcross);
}

uint64_t TexAtlas::tileBytes(int tex, int level, int x, int y) const {
	const int w = std::min(side, width(tex, level) - x / side * side);
	const int h = std::min(side, height(tex, level) - y / side * side);
	return sampleBytes(uint64_t(std::max(0, w)), uint64_t(std::max(0, h)), sizeof(uint32_t));
}

void TexAtlas::checkSpills() {
	if(!lastSpill_.isValid())
		return;
	workers().wait(lastSpill_);
	lastSpill_.get();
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

Tile TexAtlas::getTile(Index index, const ByteBudget::Hold &covered) {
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
	Tile tile = readBack(dt->second, covered);
	addTile(index, tile);
	return tile;
}

Tile TexAtlas::readBack(const DiskData &spilled, const ByteBudget::Hold &covered) {
	Tile tile;
	tile.width = int(spilled.w);
	tile.height = int(spilled.h);
	const ByteBudget::Hold hold = covered ? covered : memory().reserve(tile.bytes());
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
	const TaskResult<EncodedTile> encoded = workers().submit([=]() -> EncodedTile {
		(void)hold;
		ProfileScope spilling(profiling, ProfilePhase::TileSpill);
		const Image &image = pixels.get();
		EncodedTile made;
		made.lossless = !image.isOpaque();
		made.bytes = made.lossless ? WebpEncoder::lossless().encode(image) : JpegEncoder(jpegQuality).encode(image);
		return made;
	}, {pixels});
	//The tiles are encoded in whatever order the threads get to them and written in the order they were
	//spilled in, each after the one before: when the file takes no more, the tiles that are not written are the
	//same whatever the number of threads, and all have the failure of the first
	lastSpill_ = workers().submit([=]() -> SpilledTile {
		(void)hold;
		ProfileScope spilling(profiling, ProfilePhase::TileSpill);
		const EncodedTile &made = encoded.get();
		SpilledTile spilledTile;
		spilledTile.lossless = made.lossless;
		spilledTile.size = made.bytes.size();
		std::lock_guard<std::mutex> locker(*lock);
		spilledTile.offset = file->append(made.bytes.data(), made.bytes.size());
		return spilledTile;
	}, {lastSpill_, encoded});
	return lastSpill_;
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
