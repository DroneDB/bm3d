#ifndef TEXPYRAMID_H
#define TEXPYRAMID_H

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../common/build_profile.h"
#include "../common/ordered_executor.h"
#include "../common/scratchfile.h"
#include "../common/work_progress.h"
#include "../io/image/image.h"
#include "../io/image/tone_map.h"
#include "../io/mesh/meshloader.h"

namespace bm3d::detail {

class TexAtlas;

//One tile of a level of a texture. Its size is known when it is planned and its pixels when the task
//that makes it is done (a tile that is read back from the scratch file, or made smaller from the
//level below): the cache counts it from the first, which is what keeps what it holds, and what it
//spills, the same whatever the number of threads.
struct Tile {
	int width = 0;
	int height = 0;
	TaskResult<Image> pixels;

	//A tile whose pixels are there
	static Tile of(Image image);
	uint64_t bytes() const { return uint64_t(4) * uint64_t(width) * uint64_t(height); }
};

//The part of a tile a rectangle takes, and where it goes in the rectangle
struct TileUse {
	Tile tile;
	int x, y;      //where it goes in the rectangle
	int sx, sy;    //the corner of the part of the tile
	int w, h;      //its size
};

//What a rectangle of a level is made of: the tiles that it reads, in the order it read them (which
//is the order the cache saw them). The tiles may still be made: compose() is for when they are done.
class TileRead {
public:
	int width = 0;
	int height = 0;
	std::vector<TileUse> uses;

	//Adds the tasks that make the tiles to `into`
	void addTasks(std::vector<TaskHandle> &into) const;
	//The bytes of the tiles it reads, each counted every time
	uint64_t tileBytes() const;
	//The rectangle, from tiles that are all done
	Image compose() const;
};

//split and store in temporary files large textures for better access
class TexLevel {
public:
	TexAtlas *collection;
	int tex, level;
	int width, height;
	int tilew, tileh;              //how many tiles to make up side.
	//std::vector<int64_t> offsets; //where each tile starts in the cache.

	//Makes this level of texture `tex` from its image and gives the tiles to the cache
	void init(int tex, TexAtlas *c, Image& texture, int _level);
	//The tiles the rectangle reads, which it asks of the cache in the order it needs them (this
	//changes what the cache holds: the thread that builds does it), and a prune of the cache after
	TileRead plan(int x, int y, int w, int h);
	//The rectangle, when the tiles are made: plan() and then waiting for the tiles
	Image read(int x, int y, int w, int h);
	//this level, scale times the size of parent
	void build(TexLevel &parent, float scale);
	//void build(Image img);
};

//manage a pyramid of splitted textured
class TexPyramid {
public:
	TexAtlas *collection;
	std::vector<TexLevel> levels;

	void init(int tex, TexAtlas *c, Image &texture);
	TileRead plan(int level, int x, int y, int w, int h);
	Image read(int level, int x, int y, int w, int h);
	void buildLevel(int level, float scale);
};

//Collection of tex pyramids, level 0 is biggest one (bottom).
//
//The cache of tiles is changed by one thread only, the one that builds, in the order of the serial
//build: it decides which tile is in memory and which is spilled, and starts the tasks that encode a
//spilled tile and decode a tile that is read back. Those tasks (and the ones that make a level
//smaller) run on the executor; a tile asked for before they end is waited for by the tasks that
//need it, not by the cache.
class TexAtlas {
	//what an atlas that was given no executor uses: first, so that they are the last to go, after the
	//tiles whose tasks hold the budget
	std::unique_ptr<OrderedExecutor> ownExecutor_;
	std::unique_ptr<ByteBudget> ownBudget_;

public:
	struct Index {
		int tex;
		int level;
		int index;
		Index() {}
		Index(int t, int l, int i): tex(t), level(l), index(i) {}
		bool operator<(const Index &i) const {
			if(tex == i.tex) {
				if(level == i.level)
					return index < i.index;
				return level < i.level;
			}
			return tex < i.tex;
		}
		bool operator==(const Index &i) {
			return level == i.level && index == i.index && tex == i.tex;
		}
	};
	struct RamData {
		Tile tile;
		std::list<Index>::iterator lru;   //position in the LRU list (front = most recent)
		RamData() {}
		explicit RamData(Tile t): tile(std::move(t)) {}
	};
	//Where the bytes of a spilled tile are in the scratch file
	struct SpilledTile {
		uint64_t offset = 0;
		uint64_t size = 0;
		bool lossless = false; //a lossless WebP image (a tile with alpha), or else a JPEG one
	};
	struct DiskData {
		TaskResult<SpilledTile> spilled;
		uint32_t w, h;
	};

	//the side of a tile: reading a rectangle loads, and decodes when spilled to disk, every tile it
	//touches, so the tiles stay small next to the few hundred texels a node reads
	const int side = 1024;
	std::vector<TexPyramid> pyramids;
	//the side of a level relative to the one below when the builder simplifies the triangles:
	//sqrt of the simplification ratio, so each triangle keeps its texels
	float scale = 0.70710678;
	int quality = 92;
	uint64_t cache_max = 2000000000;
	uint64_t cache_size = 0;
	BuildProfile *profile = nullptr;

	//Where the work of the atlas runs and how much of it is in flight (see OrderedExecutor and
	//ByteBudget): given before the atlas is used, and outliving it. An atlas with none uses an
	//executor of one thread, which runs each task as it is submitted.
	OrderedExecutor *executor = nullptr;
	ByteBudget *budget = nullptr;

	TexAtlas() {}
	TexAtlas(const TexAtlas &) = delete;
	TexAtlas &operator=(const TexAtlas &) = delete;

	void addTextures(std::vector<Image>& textures);
	//will actually fill width and height information. The samples wider than 8 bits (the 16 bit or
	//float TIFFs of multispectral and thermal models) of every texture are mapped to 8 bits by one
	//stretch of them all, so that the pieces of the model in different textures get the same
	//brightness for the same value.
	//progress, when not null, is told the bytes of the texture files, which each one is read twice
	//for: once for the stretch and once for the pyramid
	bool addTextures(std::vector<LoadTexture> &filenames, bm3d::detail::WorkProgress *progress = nullptr);
	TileRead plan(int tex, int level, int x, int y, int w, int h);
	Image read(int tex, int level, int x, int y, int w, int h);
	//every texture at this level, scale times the size of the level below
	void buildLevel(int level, float scale);

	int width(int tex, int level) const { 
		if(tex < 0 || tex >= (int)pyramids.size()) return 1;
		if(level < 0 || level >= (int)pyramids[tex].levels.size()) return 1;
		return pyramids[tex].levels[level].width; 
	}
	int height(int tex, int level) const { 
		if(tex < 0 || tex >= (int)pyramids.size()) return 1;
		if(level < 0 || level >= (int)pyramids[tex].levels.size()) return 1;
		return pyramids[tex].levels[level].height; 
	}
	void flush(int level);
	void pruneCache();
	void addImg(Index index, Image img);
	//Puts a tile in the cache, as the most recently used, and spills what does not fit
	void addTile(Index index, Tile tile);
	//The tile, asked for: as the most recently used when it is in memory, read back from the scratch
	//file when it was spilled (the bytes that were written, not the pixels it had before)
	Tile getTile(Index index);
	//A tile of tileWidth x tileHeight pixels made by a task from the rectangle `read`: make(image) is
	//run when the tiles of the rectangle are made. The task holds the bytes it needs meanwhile.
	Tile makeTile(TileRead read, int tileWidth, int tileHeight, std::function<Image(const Image &)> make);

	//Waits for the tasks that make the tiles of the rectangle, running the ones that are ready meanwhile
	void waitFor(const TileRead &read);

	std::map<Index, RamData> ram;
	std::map<Index, DiskData> disk;
	std::list<Index> lru_list;        //front = most-recently-used, back = LRU eviction candidate

	//The tiles that do not fit in RAM are kept here as JPEG images (lossless WebP images for the
	//tiles that are not opaque: JPEG has no alpha, and the cutout is kept as it is), in a temporary
	//file created next to storage_prefix (the system's temporary folder when it is empty) the
	//first time one is needed.
	ScratchFile storage;
	std::string storage_prefix;

	//Spilling and reading back run on several threads, and the file takes one at a time
	std::mutex storage_lock;

	OrderedExecutor &workers();
	ByteBudget &memory();

private:
	void pruneCacheLocked();
	TaskResult<SpilledTile> spill(const Tile &tile);
	Tile readBack(const DiskData &spilled);

};

} //namespace
#endif // TEXPYRAMID_H
