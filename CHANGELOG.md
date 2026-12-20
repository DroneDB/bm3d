# Changelog

All notable changes to bm3d are listed here. The version is in `VERSION`.

## Unreleased

- **The quotes round the name of an `mtllib` line are not part of the name.** Metashape writes `mtllib "my model.mtl"`. The quotes were taken as part of the name, so the `.mtl` was found only when it had the name of the `.obj`; with another name the model was built without its materials and textures, and nothing said so. Texture names in the `.mtl` were already read without their quotes. An `mtllib` line without a name now leaves the `.mtl` with the name of the `.obj`, as no `mtllib` line does. The file of any other model is the same as before.

## 1.5.0

Textures too large to be whole in memory are read a row of tiles at a time, and PNG textures are read by libpng. A model with a texture of 24576 x 24576 pixels (an atlas that OpenDroneMap writes, 2.4 GB of pixels) was refused before ("could not load texture: ... too large", exit code 2) and is built now. A texture with a side longer than 65536 pixels is refused as invalid input. **The file of a model that has none of the textures read in rows is the same bytes as 1.4.0 writes**; the file of a model that has one has the same geometry and differs in a few node textures (below).

- **PNG is read by libpng, not stb.** stb counts the sizes of a picture in 32 bit integers and refuses one whose pixels take more than 2 GiB (about 23170 x 23170 pixels, 16383 x 16383 for 16 bit samples). libpng has no such limit and hands out the rows of the image as it decodes them, with three rows of samples besides the pixels, where stb held a picture of its own as large as the pixels. The pixels are those stb gave: palette and gray images become RGB, the transparency chunk the alpha, 16 bit samples are scaled to 8 with rounding, the transparent gray of a gray image of 2 to 8 bits is black, and a damaged checksum, or a damaged chunk the image does not need, is not an error (stb read neither). The tests of the decoding of PNG pictures pass unchanged. stb still reads BMP, GIF and TGA. libpng moves from the test dependencies of `vcpkg.json` to the dependencies of the program, and the CMake package finds it.
- **A texture that is read alone is read in rows.** The textures whose headers say that they take far more memory than the others of the model (any texture of more than 2 GB of pixels among them) were already read alone; their decoded image was then cut into the 1024 x 1024 tiles of the texture cache. Now the decoder gives its rows to a `TileRowSink`, which cuts them into tiles one row of tiles at a time: what the texture takes is one row of tiles (1024 rows of pixels) and the cache, not the whole image. The decoders of PNG and JPEG hand out rows as they decode them (`ImageDecoder::decodeRows`, `ImageCost::inRows`); for an interlaced PNG, a WebP, a TIFF, a BMP, a GIF and a TGA the whole image is decoded first, as before. The tiles are those of the whole image (a test reads both ways, with a cache that holds every tile and one that holds none), and they go to the cache from the top row of tiles down instead of from the bottom up.
- **Why the file of some models differs.** The cache spills the tiles it does not hold as JPEG images, and which tiles it spills depends on the order it was given them. For a model that has a texture read in rows, a few node textures are made from other spilled tiles than with 1.4.0; the geometry, the node table and every payload are the same bytes. Measured on the two models of the 38 below whose file differs: 67 of 2267 node textures differ, at 42.4 dB PSNR at worst (median 47.3), and 11 of 3289, at 44.6 dB at worst (median 52.3). The file is the same with any number of threads (the content hash of the model of 24576 x 24576 textures is the same with 1, 8 and 30 threads).
- **The longest side of a texture is 65536 pixels.** A texture whose header says more is refused, whole or in rows, before its pixels are made, as invalid input (exit code 2): the header is damaged, or the texture holds far more detail than a model shows. `textureSizeAllowed` and `MaxTextureSide` (`image.h`) say it once for every decoder.
- **Measured** with `--threads 8` on a 32 thread machine, against the build of 1.4.0:
  - the model of 24576 x 24576 textures (two of them, 2 x 2.4 GB of pixels, 352k triangles): refused by 1.4.0; built by this version in 20.15 s (median of three builds, 20.11 to 20.29 s) with a peak of 4484 MiB. With the same textures converted to JPEG, which 1.4.0 reads, the median of three builds is 14.86 s and 6361 MiB with 1.4.0 and 14.91 s and 4225 MiB with this version (-34 % memory).
  - `TexturedModel` (72 PNG textures, 1.56 gigapixels): the same file (same SHA-256), median of five builds 32.39 s with 1.4.0 and 29.26 s with this version (-9.7 %), 5097 and 5219 MiB (+2.4 %).
  - 38 other models (32 OpenDroneMap, Metashape and other photogrammetry models, test models and `OfficePlan`), one build each: 35 identical files, 3 with the geometry the same and a few textures different (above; two of the three are the same model); 339.0 s in all with 1.4.0, 317.0 s with this version (-6.5 %).

## 1.4.0

The texture of a node is written right after the payload of the node, and the viewer reads the two with one request. The model is the same: the payloads, the textures, their numbers and the index records are the same bytes as 1.3.0 writes for the same input, in another order, so the file has the same size. **The content hash of the files of this version differs from the one of 1.3.0 for every model that has textures and more than one node** (the golden files `terrain` and `tiles`; the other nine, the models without textures and with one node, keep their hash).

- **Each texture follows its node in the file.** Before, the file held every payload and then every texture, so
  that a viewer needed two Range requests for a node, one for the geometry and one for the texture, and the two
  could be far apart. Now the writer puts the texture of a node at the first multiple of 8 after the payload of
  the node. A texture that several nodes name follows the first of them in the file, and a texture that no node
  names comes after the last node. The texture numbers do not follow the order of the nodes (the graph is
  turned round before it is saved), so the writer is given a texture by its number
  (`Bm3dWriter::addTexture(id, ...)`), puts it where the file is, and checks in `finish()` that every number was
  added once; the saver reads each texture back from its scratch file when its node is written, one at a time,
  so that the bytes it holds do not grow with the number of nodes in flight. The nodes are still compressed on
  the threads and committed in the order of the graph, so the file is the same with any number of threads
  (checked with 1, 8 and 30). `docs/FORMAT.md` sections 2, 9 and 12 describe the order, as what this writer does:
  a reader still does not assume a layout.
- **Why the content hash changes, and what does not.** The hash covers every byte but the metadata, the order of
  the items included (`docs/FORMAT.md`, section 9). The format version is still 1, the header and the index
  have the same layout and the same size, and only the offsets in them differ. `scripts/dump.py chunks OLD NEW`
  shows that two files hold the same payloads and textures (the multiset of chunks, and each payload and each
  texture by its number) and the same node and patch tables but for the offsets, and `scripts/dump.py layout FILE`
  whether a file has each texture after its node. A model of 1.3.0 is not rebuilt: its file is valid and the
  viewers read it as before.
- **Measured** on `aukerman` (806 nodes, 806 textures) and `TexturedModel` (4910 and 4910) against the build of
  1.3.0, with 1, 8 and 30 threads: the payloads and the textures are the same chunks (each payload and each
  texture, by its number, is the same bytes), the file has the same size (51 245 943 and 356 635 232 bytes; the
  metadata has the number of threads), the content hash is the same with 1, 8 and 30 threads, and the
  time and the peak memory of the build are those of 1.3.0 (`aukerman`, 8 threads, three runs each:
  5.8 to 6.1 s and 1.87 GB with 1.3.0, 5.7 to 8.0 s and 1.88 GB with this one, on a machine that other work shared).
- **Old files keep working in both directions.** The viewer of 1.1.3 opens the files of this version (its tests
  and its browser tests pass with the new fixtures), because the index says where each texture is. The viewer of
  this version reads the files of 1.0.0 to 1.3.0 with two requests for a node, as before.
- A node whose texture follows its payload in the file (files written by bm3d 1.4.0 and later) is read with one Range request instead of two. Files written by earlier versions are read as before, and a model stored in the cache by an earlier viewer is still served without a request for a node.
- The range requests for nodes that are open at the same time on one WebGL context are limited to 6. A node takes one or two of them, the node with the largest error goes first, a request that is made again counts, and the requests of a node that is dropped before it arrives are stopped. More than one node is started in one update of the cache, as many as the free requests allow.
- The first view of a model shows as soon as its coarsest node arrives: until a model has a node to draw, its root is loaded alone, with all the bandwidth, and its other nodes start right after it (other models on the same context load as usual meanwhile).
- New option `fade` (milliseconds, default 0): nodes appear with screen-door dithering with the 8 x 8 Bayer matrix, with no hole while one appears, for the material of the viewer and for every built-in three.js material of the application (a `ShaderMaterial` draws as without a fade). `onUpdate` is called for each frame while a fade lasts; `model.fade` and `model.fading` are new. With `fade` 0 the viewer draws exactly as before.
- On Linux the scratch files of a build (the caches next to the output, and the ones in the temporary folder) never have a name in their folder: a build killed at any moment leaves none of them. Before, each was named for the instant between its creation and the removal of its name, and a build killed in that instant, as one killed at its first progress line could be, left the cache file next to the output. A file system that has no unnamed files gets a named one as before; on Windows the system deletes the files when the process ends, as before.
- Faces whose texture coordinates all lie on one point or on one line (CAD exports use the texture as a colour picker this way) keep the colour they pick. Their piece of texture, two or three texels wide, was averaged with the grey packed next to it when the node texture was made smaller and stored as lossy WebP, and lost about half its chroma (orange walls came out grey-mauve); it is now cut to the texels the face reads (so a palette of one-texel swatches keeps each colour) and has a border of its own colour, four texels of the stored texture wide. A node with very many such faces stays within a few node textures: the borders are left out when they cannot fit. The texels along a line were also given the one colour of the texels that no face reads, all but those at its corners; they are kept now. A node without such faces is built to the same bytes as before.

## 1.3.0

The build uses the threads it is given for all its work, not only for the encoding of the textures, and writes the same file with any number of them, and the file of 1.2.0: the content hash is the one of 1.2.0 for the models it was checked on (`bush`, `P2020572`, `aukerman` and `monolith2` with 1, 2, 4, 16 and 30 threads; `market-field`, `TexturedModel` and `waterbury`, which spill their textures to disk, with 2, 8 and 30; `OfficePlan`, which repeats its textures, with 8 and 30), and two builds with the same number of threads write the same bytes. Only the version in the generator of the metadata block differs from 1.2.0.

Measured on a 32 thread machine with no other work (one-minute load below 4 before each model; 3 runs of each
version, in turn), median against 1.2.0 on the same model. With 8 threads: `aukerman` 12.5 s to 6.7 s,
`TexturedModel` (1.6 gigapixels of texture, which spills) 116.0 s to 32.8 s, `zoo-master` 243.5 s to 62.9 s,
`market-field` 57.5 s to 25.3 s, `lighthouse` (moved to the origin) 87.1 s to 30.3 s, `kbea` 439 s to 124 s,
`OfficePlan` 89.1 s to 43.1 s. With 30 threads: `TexturedModel` 114.6 s to 18.7 s, `zoo-master` 244.6 s to
35.3 s, `kbea` 415 s to 76 s. With 2 threads: `aukerman` 16.3 s to 13.2 s, `TexturedModel` 140.7 s to 101.1 s.
The peak memory is at most a quarter more than 1.2.0's and 64 MiB for each thread in what was measured
(`TexturedModel`, 8 threads: 4585 MiB to 5062 MiB; `zoo-master`, 30 threads: 4578 MiB to 6316 MiB; and the
models made to take the most, below).

- **Every phase of the build runs on the threads.** The nodes of a level are made in stages: the triangles
  of a cell are copied out of the kd-tree, split along their seams, and the texture of the node is planned
  (the charts, how they are cut and packed, what they read of the pyramid) on a thread; the texture is drawn,
  the node serialized, simplified and its texture encoded as WebP on a thread; and the node is put in the
  graph on the thread that called `build()`. The levels of the texture pyramid are made smaller on the
  threads, the tiles that do not fit in memory are encoded and decoded on them, the texture files are decoded
  on them, and the nodes are compressed with corto on them when the file is saved. With one thread the
  program starts no other thread and does what it did, in the same order; with two, the thread that builds
  works as well as the other, instead of waiting for it. The reading of the mesh, the kd-tree of each level
  and the writing of the file stay on the thread that called `build()`; with many threads they are what is
  left of the time (0.8 s of the 5.6 s of `aukerman` with 8 threads).
- **The same file whatever the number of threads.** Whatever changes the state the next work reads is done by
  the thread that called `build()`, in the order of the build with one thread: which tile of the pyramid the
  cache keeps and which it spills (the cache is asked for the tiles of a node in the order of the nodes, and
  for each tile in the order the node reads them), the order of the textures in the store, the graph, the
  triangles that go to the next level. The threads only compute values from what nothing changes meanwhile.
  A tile that was spilled is read back from the bytes that were written (a JPEG of an opaque tile) and never
  from the pixels the tile had, which a node that read it earlier still holds, so that the pixels a node reads
  do not depend on which thread ended first. One executor (`src/common/ordered_executor`) replaces the pool
  that encoded the textures and is the only place the code that builds a model starts a thread (a test reads
  the sources for it): its tasks run in the order they were submitted once the tasks they wait for are done,
  a task waits for none while it holds a thread, the thread that calls helps when it waits, and the results
  are taken in the order the caller asks. The executor, with its threads, is gone when `build()` returns or
  throws.
- **The memory is bounded.** The bytes that the tasks in flight hold for textures and compression (the canvas of
  a node, the list of what it reads and the tiles it reads, the tiles being spilled or read back, a chunk being
  compressed) are held to 64 MiB for each thread by a budget the calling thread takes from before it starts the
  work, and one piece of work is always admitted. The meshes of the nodes in flight are not counted: there
  are at most two for each thread and two more. A node asks for the tiles it reads in parts of as much
  as a thread may hold, each drawn and let go of before the memory of the next is taken, so that a node of
  small charts all over the textures does not keep them all: a model of 32 JPEG textures of 8192 pixels
  whose nodes read every tile takes 5.0 GiB with 8 threads (4.2 GiB with 1.2.0). The textures that are decoded at
  the same time are held to an eighth more than decoding one at a time takes (the cache and a texture) and
  that limit, by the size that the header of each file says and what its decoder keeps besides (the
  coefficients of a progressive JPEG, the second picture that stb makes, the mask of a cutout): 16 JPEG textures
  of 16384 pixels and one colour, 4 MB each, take 7.0 GiB with 30 threads (4.9 GiB with 1.2.0). A texture
  whose header says that it takes more than 16 times what the median one does (and more than 64 MiB), or more
  than the cache holds, is decoded alone and does not count in what the others may take, as a header may say
  what the file does not have. The samples of TIFF textures are counted within the limit of the budget, the
  strip that is decoded included. With glibc the program has the blocks of 4 MB and more mapped on their own: the
  tiles, which any thread makes and any other lets go of, left holes in the arenas of the threads.
- **A tile that cannot be written ends the build.** The tiles that are spilled are encoded on the threads and
  written in the order they were spilled in, each after the one before: when the disk is full the tiles
  that are not written, and the error, are the same whatever the number of threads. The first failure ends
  the build at the end of the reading of the textures or of the level, or earlier at the first node that
  reads such a tile back.
- **What a failed build leaves.** The executor lets go of the tasks it drops with what they captured, the ones
  that wait for others included, and memory that runs out in it is an exception of the call that asked
  for it: the threads ask for none when they end a task, and an executor that cannot be made joins the
  threads it has started.
- **Warnings and failures are the first node's.** The warnings a node gives are told to the logger on the
  thread that called `build()`, in the order of the nodes, whatever the number of threads. When nodes fail
  the failure is that of the first node in the order of the nodes, whatever the stage they failed in and
  whichever got there first: the nodes before it are put in the graph first (one of them may fail in a later
  stage), the warnings up to it are told, and the work after it is dropped. The first texture that cannot be
  decoded, in the order of the materials, is the one the message names.
- **`BM3D_PROFILE=1`.** The build ends with a line for each phase in the warnings (`profile reading-mesh: 0.187 s`):
  the wall time of the reading of the mesh and of the textures, of the kd-trees, of the levels and of the
  saving, and the time the threads spent in each stage of a node, added up (`of thread time`). Without the
  variable, or with another value, nothing is added.
- **VCGLib patch 0013.** The simplification and the packer kept their working data in function-local
  statics (the vertices a collapse locked, the temporary quadrics and the parameters of the textured collapse,
  the marks of the heap, the counters of failures, the statistics of the packer), and the flags of the
  vertices, faces, edges and tetrahedra handed out their user bits from a static counter: two simplifications
  at once wrote to the same vector, and the counter, given back in another order than it takes, left the flags
  of a mesh wrong (a different file in some builds with 16 threads). They are `thread_local`, each starting as
  the static did (`scripts/sync-vcg.py --check` passes; `PROVENANCE.md` lists it).
- **Packing a node takes the memory of the number of its charts.** The packer of VCGLib fills a grid of the
  container with zeros and marks the cells that the charts cover, up to 1.2 GB for each thread: the packer
  of the builder (`src/build/rect_packing`) keeps the spans that are taken of each band of rows that are alike,
  and gives the same places (`OfficePlan` with 30 threads takes 1.8 GiB instead of 5.6 GiB; 1.4 GiB with
  1.2.0). And a node that repeats a texture of a few texels a million times keeps a few records and not one
  for each repeat: the tiles are asked of the cache once for the repeats that are alike.
- **A thread sanitizer job in `sanitizers.yml`** runs the unit, integration, robustness and determinism
  tests under ThreadSanitizer. Tests: the executor and its budget, the order of the warnings and of the
  failures of the nodes with a fault in a stage of two nodes, spilled tiles and a cache that holds less than a
  tile on 1 to 16 threads, models that spill and chunks that are not mapped when they are saved, the
  simplification of several meshes at once, the lines of `BM3D_PROFILE`, the source of the build has no
  other thread, and, with an operator new that counts and fails, what reading the textures and drawing a node
  allocate and memory that runs out in the executor.

## 1.2.0

Models with projected coordinates are built, models that repeat a texture are built in a size and a time in proportion to their input, the command line and the library report how far a build has got, and `build()` returns what it found out about the input. The exit code of one refusal changes from 1 to 2 and `build()` no longer returns `void` (below). The files of models near 0 that repeat no texture are the same, metadata included (but for the version in the generator).

- **Models far from 0 are built.** A survey in a projected system has a first vertex like
  `1200133.06 8179735.03 47.5`, where a float has steps of 0.125: the loaders stored the positions as
  floats as read, the vertices of a model fell on the same few values, and the builder refused the model
  ("Quantiziation is too severe", naming two options bm3d does not have). Now each axis whose first
  coordinate (the first `v` line of an OBJ, the first element of a PLY, the first vertex of the first
  facet of an STL) is 10000 or more from 0 has an origin, the floor of that coordinate, which the
  loaders subtract from every position in double before the conversion to float; an axis below 10000 has
  an origin of 0, and its positions get no arithmetic at all. Vertices 0.01 apart stay apart at the
  distance of that example. Normals, texture coordinates and colours are not touched. The metadata block
  has the origin as `"bm3dOrigin":[x, y, z]` (after `source`, only when it is not 0 on every axis) and
  `source.bounds` is in the coordinates of the input, written in double precision on the axes that have
  an origin (`docs/FORMAT.md`, section 7). `dump.py --metadata` and `loadMetadata` of the viewer return
  the member. A model that is near 0 has no member and the metadata it had.
- **A binary STL and a PLY of `float` coordinates far from 0 give a warning.** Such a file holds 32 bit
  positions, which lost their precision before the builder saw them: it builds the model and says, once
  for the build, that it cannot recover it.
- **The precision check is an invalid input (exit code 2, was 1).** A model that is far from its first
  vertex, or from 0 on an axis where the first vertex is near it (a stray vertex at 0 0 0 of a model at
  1200133 8179735), has too few bits left to be told apart, which no origin mends. The build ends with
  the input error and a message that says the model is far from the first vertex or from the origin and
  that the model has to be moved, where it was a build failure (exit code 1) with a message about the
  options `-T` and `-G`. The check is made once, on the mesh as it is read, and not again at each level.
  On an axis that has an origin it compares the step of the floats with the size of the model, also
  where the model is less than a unit wide; on the others it is the check it was. An input of which
  no triangle is left is told that its first vertex may be too far from it, when it has an origin.
  **A program that maps exit code 1 to a failure of the machine will see 2 for this input.**
- **`build()` returns `BuildResult`.** The origin of the build, `double origin[3]`, in the units of the
  input: the position in the input is the position in the file plus it. It was `void`; a caller that
  ignores the return value is not changed.
- **`BuildOptions::progress` and `bm3d --progress`.** The function is called with the phase
  (`reading-mesh`, `reading-textures` for a model with textures, `building-levels`, `saving`, in that
  order) and a fraction from 0 to 1, on the thread that called `build()`, each time the fraction grows
  and each time the phase changes. The fraction never decreases, also when the build is tried again with
  smaller nodes or without textures (the phases then start again from `reading-mesh`, and the fraction
  keeps its value until the new try is past it); it is 1 only in the last report of a build that
  succeeded, made after the file has its name and after the warnings of the end of the build. It is
  worked out from the bytes of the mesh and of the textures read, the triangles of the levels made and
  the nodes saved, never from a clock. An exception thrown by the function stops the build as one thrown
  by `logger` does: it leaves no output, and an earlier file as it was, unless it is thrown after the
  file has its name (by the last report, or at a warning of the end of the build), when `build()`
  throws and the finished file stays. `--progress` prints `bm3d: progress <fraction> <phase>` on
  standard output each time the whole percent changes: at most 101 lines, four decimals (cut, so only a
  finished build prints `1.0000`), flushed, and never in the middle of a heartbeat line, which is as it
  was. Giving the option twice is a usage error like a second `--threads`; the exit codes and the
  output without the option are unchanged.
- **A texture that repeats over a surface no longer cuts the model into tiny nodes.** A texture is
  tiled when the triangles that use it cover more than 4 units of its texture space (more than
  four repeats of it; the area is summed in double precision as the file is read, and a shift of
  the coordinates by whole repeats does not change it). The kd-tree cut a leaf whose texels
  weighed more than a node holds down to 32 triangles, counting every repeat as new texels; a
  floor or a facade that repeats a small picture 50 times made hundreds of nodes of a few
  triangles whose textures were the same picture. The weight of a tiled texture alone now cuts a
  leaf only down to a sixteenth of a node (1024 of the 16384 triangles); a leaf whose texture that is not
  tiled weighs more than a node still goes down to 32. Models without a tiled texture build the
  same tree. Where the levels that only make a texture coarser are counted, the repeats of a tiled
  texture count at most the texels of one node texture.
- **The pieces of texture a node repeats are made smaller until they fit its texture.** The packing
  already halved the longest side of the pieces that repeat their texture (from 4096 to 64 texels)
  until they packed; it now also halves it until those pieces hold no more texels than a node
  texture (the largest side squared), as they are then scaled down to that size anyway. At 64
  texels they may hold more. A piece smaller than the limit keeps its size, and a node without
  such pieces, or a build without a limit on the node texture, is made as before. A surface that
  repeats a texture 50 times takes 52 nodes and 37 million texels in the file instead of 620 nodes
  and 351 million, and the architectural model OfficePlan (repeated textures, 194,603 triangles) writes
  134 MB instead of 827 MB.

## 1.1.4

The viewer applies a new target error without the camera moving. The files the builder writes are the same, and the builder is unchanged; its version follows the release.

- **A new target error applies without a camera movement (viewer).** `setTargetError` changed the
  error of the WebGL context, but the traversal of a model returned early while the view was the
  same, every node it had chosen was there and none was waited for, and did not look at the error:
  the new error took effect only when the camera moved next. The traversal now also runs again when
  the target error differs from that of its last traversal, so the nodes a smaller error needs are
  asked for, and a larger one draws fewer nodes, in the next frame. Models drawn on one context
  each compare with their own last traversal.

## 1.1.3

Textures that cut texels out are kept and drawn as cutouts, the colours of faces stay sharp along their borders, and the faces without a texture of a textured model keep their colour. PLY files of mixed property types and float colours, and texture coordinates outside 0..1, are read. A file with a cutout opens in an older viewer, drawn opaque. The files of models without cutouts, colours of faces or faces without a texture beside textured ones are the same, but for the coarse levels of textured models whose simplified texture coordinates fall just past an edge of their texture (below). The viewer draws cutouts, draws both sides of the triangles and gives the principal axes of a model.

- **Textures that cut texels out are kept (`map_d`).** A material whose `map_d` names its own
  texture (as the OBJ of a glTF material with `alphaMode: MASK` does), or a mask, cuts out the texels
  whose alpha is below half: the alpha of the texture, or of the mask, or the luminance of a mask
  that has no alpha (a mask of any size, read at the nearest pixel). Every decoder keeps the alpha
  now, and a texture without `map_d` is read opaque as before, whatever alpha its file has. The
  alpha goes through the levels of the texture (the downscaling averages it and weighs the colours
  by it, so the colours of the texels cut out do not tint the others; the tiles spilled to disk are
  lossless WebP images, JPEG has none) and is cut at half in each node texture, which is written as
  a WebP image with an alpha only when it cuts out a texel: 0 and 255, without loss, with the colours
  of the texels cut out kept. Before, the alpha was dropped when the texture was read, so the texels
  a mask cut out were drawn (the masked-out part of a gold leaf decal covered the dish under it). The
  format is unchanged: the WebP image says whether it has an alpha (docs/FORMAT.md, section 6). The
  textures of a model without `map_d` are the same bytes.
- **The viewer draws cutouts.** It tells a texture with an alpha by the header of its WebP image
  and, once one has arrived, sets an alpha test of 0.5 (`CUTOUT_ALPHA_TEST`) on the material it made;
  `Bm3dObject.hasCutout` says so to an application with a material of its own. The material it makes
  reads the vertex colours as red, green and blue: their alpha (the opacity of a material, which the
  viewer does not blend and always drew opaque) does not take part in the test. A viewer of 1.1.2 or
  older draws a file with cutouts opaque.
- **The colours of faces keep their borders.** The colour of a material (OBJ `Kd`) or of an STL
  face is the colour of every corner of its faces, and the builder merges the vertices of a node by
  position, so a vertex shared by faces of two colours kept one of them and the triangles of the
  other side were drawn with a gradient towards it: a sawtooth along every border. A face whose corners
  have one colour now keeps it through the simplification, and the vertices of a node are split by it
  when the node is written, as they are by texture coordinates; positions are not moved, so nothing
  cracks. A node that has more vertices than a node holds once split is built again with smaller
  nodes, as one with a fragmented texture already was. The colours of vertices (PLY, `v x y z r g b`)
  are not split. A plain version of the CarConcept sample (its 22 materials, without textures) has 1.1 %
  more vertices (247 540 instead of 244 938); models without colour borders are the same bytes.
- **The faces without a texture of a textured model keep their colour.** The vertices of a face
  without a texture (a material with `Kd` and no `map_Kd`, in a model where other materials have one)
  were given the texture coordinates (0, 0), which read whatever texel lay there in the node
  texture: another colour in each node, which tinted the faces and drew the borders between nodes as
  jagged edges of two shades (the body of the CarConcept sample). Each node texture with such faces
  now has a square of 16 x 16 white texels that they read, so they show the colour of their vertices.
  Models whose faces all have a texture are the same bytes.
- **The viewer gives the principal axes of a model.** `Bm3dObject.computePrincipalAxes()` returns
  the centre, the axes and the extents of the vertices of the coarsest level once its node has
  arrived. A flat model (one quad, a planar drawing) has almost no extent along its last axis, the
  normal of its plane: an application can frame it face-on, where a fixed camera along that plane
  showed a blank canvas. The bounding box and sphere, built from node spheres, cannot tell such a
  model.
- **The viewer draws both sides of the triangles.** The material it makes when it is given none
  culled the back faces, so a mesh wound clockwise (a MeshLab terrain patch whose triangles face down
  while its normals face up), a mesh of mixed winding, or any open surface seen from below, showed
  only fragments or nothing. The material is now double-sided; three.js lights a back face with its
  normal turned to the camera. A material passed to `Bm3dObject` keeps its own `side`.
- **The float colours of a PLY are read.** A colour was read only from uchar channels, so a PLY
  of float colours (Assimp's `float-color.ply`, Blender's exports) was built grey. Each colour
  channel is now read from an uchar (0 to 255), an ushort (0 to 65535) or a float or double (0 to 1,
  as Blender, Assimp and VCG read them), each channel by its own type, and a value out of range is
  clamped. Other integer types are still not read as a colour.
- **Texture coordinates outside 0..1 repeat the texture.** The builder brought each texture
  coordinate on its own to its fractional part, which left a negative coordinate negative (then
  clamped to the edge of the texture) and cut every triangle that straddles an edge of the texture
  across all of it: a glTF converted to OBJ with its v flipped (v from -1 to 0, as the DamagedHelmet
  sample) was a set of streaks, and a texture tiled over a surface was smeared. Each piece of
  texture a node uses is now moved by whole repeats of its texture, which shows the same texels; a
  piece that still runs over an edge (a texture tiled several times) is cut from the texture repeated
  as a tile, made smaller when it would be more than 4096 texels on a side or when the node texture
  would not pack. A coordinate less than half a texel past an edge counts as on the edge: the
  simplified levels of an atlas move a few coordinates just past 1, which used to wrap them to 0 and
  stretch their triangles over the whole piece. Models whose coordinates are in 0..1 are unchanged
  but for that (the textured terrain fixture changes in its coarse levels).
- **The vertex properties of a PLY are read as the types the header declares.** The coordinates
  were read only when x, y and z were all floats or all doubles, so a valid vertex of mixed types (a
  double x, a float y and a short z, among float colours, as in Blender's test of the order of the
  components) was refused as having "no x, y and z coordinates" (exit code 2). Each coordinate is
  now read as whatever scalar type the file gives it, in any place among the other properties, and
  so are the texture coordinates of a vertex (a double `s` and `t` were not read, and the model lost
  its texture) and its normals. A file of float coordinates gives the same model as before.
- **A line of text before the first element of a PLY header is skipped, with a warning.** Blender
  2.4 wrote a line without the `comment` keyword after the format line (`Created by Blender3D 247 -
  www.blender.org, source file: ...`), which was a syntax error; Assimp and Blender skip it. Such a
  line is now skipped and quoted in a warning when it comes before the first element, where it
  cannot change how the data is read (VCGLib patch `0012`). An unknown line anywhere else, the rest of
  a header line longer than 511 characters, a property before the first element and a header
  without `end_header` are still invalid input.

## 1.1.2

TIFF textures of one band, of 16 bit samples and of floats are read, and samples wider than 8 bits are stretched with one map for the whole model: the multispectral models of OpenDroneMap build. The files written from 8 bit textures and 16 bit PNGs are the same, and the viewer is unchanged; its version follows the release.

- **TIFF textures of one band, of 16 bit samples and of floats are read.** The texture of one band
  of a multispectral model of OpenDroneMap is a TIFF of 16 bit samples, one per pixel, that calls
  itself RGB: libtiff's RGBA interface refused it (`Sorry, can not handle RGB image with Color
  channels=1`, exit code 2), and it refuses float samples too. Gray and RGB TIFFs of 16 bit or
  32 bit float samples, and RGB TIFFs of fewer than three samples (read as gray), are now read by
  their samples, in strips or tiles, with the samples of a pixel together or in planes; extra
  samples (alpha) are dropped. The other TIFFs (8 bit RGB, palettes, YCbCr, CMYK) are read as before.
- **Samples wider than 8 bits are stretched.** Reflectance and radiance fill a small part of the
  range of their type (6000 to 38000 of 65535 in the micasense textures, 0.003 to 0.07 in floats),
  so their high byte is a dark picture, and a float has no range of its own. They are mapped to
  8 bits by a linear stretch from the 2nd to the 98th percentile of the samples that are not 0 (0
  is the part of an atlas no photo covers, and stays black), the stretch the map view of a raster
  of one band gets in GIS programs. The percentiles are those of every texture of the model, so the
  same value has the same brightness in every texture of an atlas (each texture on its own would
  differ by up to a fifth). The channels of an RGB TIFF share the stretch, so their balance is kept.
  A 16 bit RGB or gray TIFF that libtiff read before (its high byte) is stretched too; 8 bit
  textures and 16 bit PNGs are unchanged, and so is the content hash of every reference model.

## 1.1.1

The Windows program declares itself long path aware. The files it writes are the same, and the viewer is unchanged; its version follows the release.

- **The Windows program is long path aware.** `bm3d.exe` carries a manifest (`cli/bm3d.manifest`)
  that declares `longPathAware`, so the file functions of the system, and the C and C++ library
  functions built on them, take a path of 260 characters or more. It has an effect where Windows
  allows long paths (`LongPathsEnabled` = 1 under
  `HKLM\SYSTEM\CurrentControlSet\Control\FileSystem`); the builder's own files already used the
  `\\?\` form of the path whatever the setting. Output and behaviour elsewhere are the same.

## 1.1.0

An internal restructuring of the builder: its sources are in modules, the builder is split into
classes that each do one thing, the loaders and image decoders are found through registries, the
retries are a policy, and errors are told apart by type. The files it writes are the same (the
content hash of every reference model is unchanged), the command line and the API keep their
meaning, and the API gains an optional logger for the warnings. The viewer is unchanged; its
version follows the release.

- **Sources in modules.** `src/format`, `src/build`, `src/io/mesh`, `src/io/image`, `src/compress`,
  `src/common` and `src/api`. The builder is split into `ModelDag` and `DagOps` (the graph of nodes
  and what is done to it once the levels are made), `NodeTextureBaker`, `NodeTextureStore` and
  `TextureEncoderPool` (the textures of the nodes, encoded on several threads and written in order),
  `LevelBuilder`, `HierarchyBuilder`, `ModelSaver`, `ModelBuilder` and `BuildPipeline`, which holds
  the retries as a `FallbackPolicy`. The classes take their settings in their constructors.
- **Loaders and image decoders are found through registries.** `MeshLoaderRegistry` maps the
  extension of a file to its loader (OBJ, PLY, STL); `ImageDecoderRegistry` asks the decoders in
  order and each recognises its format by the first bytes of the file; `ImageEncoder` is the
  interface of the WebP (node textures) and JPEG (tiles of the texture pyramid) encoders.
- **Errors are told apart by type.** The scratch layer throws `ScratchError`, so that a scratch file
  that cannot be created or written is a failed build, and the reading of the input turns the
  other errors of the loaders into `InputError`; the API no longer looks for the names of scratch
  files in the message. The C string that corto throws is turned into an `Error` where corto is
  called.
- **`BuildOptions::logger`.** The warnings of a build (bytes after the triangles of a binary STL,
  textures that could not be packed, nodes made smaller) are given to this function, without the
  `Warning: ` prefix. The library writes nothing to the standard streams; the program prints them
  to standard error as before, with the same text.

## 1.0.0

The first release that writes the `.bm3d` format, version 1 (`docs/FORMAT.md`), and the first that
ships the viewer, the npm package `bm3d-viewer` (a tarball attached to the release). The headline
changes since 0.2.0: the new file format with its metadata block and content hash; the viewer, which
reads it with HTTP Range requests and decodes it in a worker with corto as WebAssembly; every Nexus
name in the code replaced by a bm3d one; the same bytes on every platform and the same content hash
with any number of threads (golden files checked on Linux and Windows); a simplification that keeps
a node on its model and the precision of a small model; and release archives for Linux and Windows
with the licences of what they link. The file of a model is 0.4 % (`TexturedModel`) to 0.9 % (`OfficePlan`) smaller than
the Nexus container of the same input.

- **`scripts/compare.py` compares without the order.** The reference models were built with the order
  of equal keys of the library of the reference program, and bm3d has an order of its own, so the same
  model has its nodes cut, its levels filled and its texture pieces placed a little differently.
  `--order-independent` (the default when the candidate is a `.bm3d` file and every reference a
  format 0 file; `--exact-order` asks for the old comparison) takes what that moves little: the
  counts of nodes, patches, textures and leaves within 1 % and the levels equal, the vertices and
  faces within 1 %, the sums of the errors within 3 % (each level 10 %), the radius of the sphere
  and the error of the root within 5 % and the centre within 30 % of the radius, the texels within
  2 % in all and 25 % in each level, the size within 3 %, and the textures by their colours without
  their places (the PSNR of the sorted pixels of the nodes matched by place, 40 dB for 98 % of
  them). The tolerances are the ones the six reference models needed (the table in the script
  gives the largest deviation measured for each); the bounding sphere of the header is made by
  adding the vertices of the root one by one, so its centre moved by up to 22 % of the radius
  between the two orders. All six models pass with `bm3d --threads 8` and `--threads 1` but for the
  file size of `brighton_beach.obj`, which keeps the colours of its vertices.
- **A model of a single node keeps the precision of its input.** The coordinates are quantised to one
  step for the file, a tenth of half the smallest of the error of the root and the errors of the
  leaves. The error of a root is replaced by its radius, and in a model of a single node the node is
  the root and the leaf, so the step was a twentieth of the radius: for the sphere of 5808 triangles
  of the golden files, rounded to 2^-4 (0.0625), about the length of an edge (0.07), and 264 of its
  triangles came out flipped or flat. The step of a leaf that is a root now comes from the length a
  tenth of the edges of its triangles do not exceed (not the mean, which a chamfer along a long edge
  does not move), so that a part with small features keeps them; the leaves of a larger model keep
  the error they had. The sphere is now 2^-8, with no triangle turned by more than 25 degrees from
  the surface and no vertex off by more than 0.0068 (0.1 mean edge); the chamfers (0.07) of a block
  keep their corners within 0.007. Sizes: the sphere 12 982 -> 11 022 bytes (the estimated normals
  are better predicted from better positions), `brighton_beach.obj` 24 357 -> 25 957 (+6.6 %); the
  other reference models are of several nodes and do not change. The golden hashes of the four
  models of a single node (`wave`, `degenerate`, `book`, `sphere`), and with them the viewer's
  sphere, change; the one of the surface of several nodes (`grid`) changes with the placement of
  the vertices (the entry below).
- **A simplified node stays on the model.** The vertex that replaces the two ends of an edge was put
  at the minimum of the sum of their quadrics even where the planes of the quadric are nearly parallel
  (a flat or gently curved part with the noise of the input), where the minimum is far from the edge
  on a part of the plane that is not there. On `OfficePlan` 30 900 collapses of edges a few thousandths
  long put the vertex more than twice the length of the edge outside the box of its ends (one 1.5 away
  from an edge 0.002 long), and a node had a vertex at z = -6.4 where the input does not go under -2.5.
  The minimum is now used only when its position lies in the box of the two ends made larger by the
  length of the edge; otherwise the vertex takes the end or the middle where the quadric is the
  smallest (VCGLib patch `0011`). The texture coordinates are not checked: the minimum of a texture
  chart is often far from its ends (an edge across a seam, a wall), and the end or the middle that
  replaced it made the pieces of the node textures long and thin, with 4.6 times the texels in the
  coarser levels of one of the reference models. The plain collapse also used a minimum that was
  reported as not found without being set. After the change the vertices of every node of `OfficePlan`
  are within 0.07 of the box of the input (0.4 % of its diagonal; z from -2.50 to 6.25, the input
  -2.50 to 6.24).
- **The same bytes on every platform.** Programs built with libstdc++ and with the library of MSVC
  wrote different files for the same input, because several orders were left to the standard
  library where keys are equal. Each now has an order of its own: the triangles of a node are sorted
  by the node of their patch with a stable sort (they keep their order, which the simplification of
  a mesh without texture then reads); the border vertices whose normals are made the same are
  ordered by point, node and index; the edge collapses of equal cost are done in the order they were
  made (VCGLib patch `0008`); pieces of texture of the same size are packed in their order (`0009`);
  corto orders symbols of equal probability by symbol and the edges of the same vertices by face and
  side (corto patch `0006`). And nothing the builder writes comes any more from a function of the
  mathematical library that is not exactly rounded: the rings of the normal cone are found with
  constant cosines and sines (not `acos` and `cos`), the exponent of the coordinate step is read from
  the bits of the float (not `log2`), the levels a texture needs are counted by multiplying by 4
  (not with `log`), the quadric scale is `1e8 / diag^6` by multiplications (not `pow`; `0010`).
  `tests/golden/hashes.txt` has one hash for each model, checked on Linux and on Windows, and four
  more golden models: a textured surface of thousands of pieces of texture of the same size, 40
  triangles on one edge, a textured terrain and a sphere with vertex colours (the last two are the
  fixtures of the viewer). Unit tests give each order many equal keys and fail with the order of
  the library. Built with the input of every one of these sorts and heaps reversed (another library's
  order of equal keys), four of the reference models and three of the golden inputs give the same
  bytes; all seven differed before. The output changes: the meshes
  without texture are simplified in another order, and the pieces of the node textures sit at other
  places (the same pieces: the textures of a node have the same size and, sorted, the same pixels).
- **The checks of section 11, stated and the same in every reader.** A sphere of the header that
  is not finite is the new error `bad sphere`, and a node whose `error`, sphere or `tightRadius` is
  not finite is `bad index`. The rules of `bad index` are a numbered list, checked rule by rule, each
  over the whole table before the next, so that every reader reports the same rule and the same
  node or patch; the sink is checked byte by byte (a `-0` in it is an error). `Bm3dReader`,
  `scripts/dump.py` and the viewer's reader follow it, with tests in each (`scripts/tests/` for
  the Python reader, run by the CI on the fixtures and on the golden files).
- Size of the new container against the Nexus one, measured with `--threads 8` on the file of bm3d
  0.2.0 as of the commit that renamed the code (`dd62d72`, the last program that wrote format 0)
  and the file of this version: the benchmark model (`TexturedModel`) 358 059 008 -> 356 635 232
  bytes (-0.40 %), `OfficePlan` 761 587 200 -> 754 451 498 (-0.94 %), about 288 bytes less for each
  node and texture (`docs/FORMAT.md`, section 14). The figures compare the two files: the builder
  also changed between the two programs (the entries above).
- **Viewer.** The default `decoderPath` is found from `import.meta.url` when a decoder starts, not
  with `new URL('.', import.meta.url)`, which webpack takes for a file to bundle and stops on
  ("Can't resolve '.'"); a test bundles the package with rollup and the rule of those bundlers.
- The fixtures of the viewer's tests are written by the command line (`scripts/web-fixtures.py`:
  two of the golden files, a textured terrain and a sphere with vertex colours) instead of being
  re-packed from format 0 files, and a test checks their content hashes against
  `tests/golden/hashes.txt`.
- The Web workflow builds the command line and writes the golden files; the Python reader, the
  tests in node and the render in Chromium read and draw them. The CI workflows share the set-up of
  vcpkg and its binary cache (`.github/actions/vcpkg` and `vcpkg-save`).

- **The output is the `.bm3d` format, version 1** (`docs/FORMAT.md`), and `formatVersion()` and
  `bm3d --version` say 1. The Nexus container (format 0) is no longer written, and `bm3d` reads
  neither: its magic number is `Nxs ` and this one is `BM3D`. The differences that matter: offsets
  and lengths are `u64` byte counts and every payload and texture starts at a multiple of 8 (not
  256), a texture has its exact length, there is no sentinel row in the texture table, the colour
  is `UNSIGNED_BYTE`, the header says `CORTO_COMPRESSED` and `TEXTURE_WEBP`, and the file ends with
  a metadata block (one JSON object: `generator`, `buildOptions`, `source` with the name, vertex
  and face counts and bounds of the input, and the members given with `--metadata`).
- **Content identity.** The content hash (SHA-256 of every byte of the file but the metadata
  block, with its length field read as zero; the SHA-256 is `src/format/sha256.cpp`, as no
  library of the build has one) is what the determinism tests, the new golden tests and any
  refactor compare. The metadata holds the number of threads, the name of the input and the
  version of bm3d, so two files of the same model differ in their bytes and not in their hash.
- `--metadata <file.json>` is stored. A top-level key `generator`, `buildOptions`, `source`, one
  that starts with `bm3d`, or one given twice, and a block over 1 MiB, are a wrong command line (exit
  code 64) refused before the build starts. The library has the same in `BuildOptions::metadata`
  (refused with `ErrorKind::InvalidArgument`) and `metadataError()`.
- **The counts of a node are the encoder's.** corto drops the triangles with two equal vertex
  indexes and then the vertices only they used, and moves the end of every group to match. The node
  record and the patches of the new format are written from the encoder after it has run (before,
  from the counts the builder gave it, which a decoder then found to differ), and a node whose
  triangles are all dropped is an error: the format has no nodes of points. The cone of a node is
  four zeros when its axis is not longer than 0.001.
- `src/format/` is the one place that knows the file: the records with their sizes asserted and
  their fields written and read one by one in little endian (`bm3d_format`), `Bm3dWriter` (the
  header, the index, the payloads, the textures and the metadata, written under `<output>.part` and
  renamed), `Bm3dReader` (every check of section 11 of the specification in its order, lazy access
  to nodes and textures, the metadata and the content hash), the metadata block (`metadata`),
  the JSON checker (moved there from `src/api`) and the SHA-256. The builder saves through the
  writer, node by node, with no intermediate file: the uncompressed container that the builder
  wrote for the compression to read back (`<output>.tmp.bm3d`) is gone with the format 0 writer,
  and so are `dag.h`, `signature.h`, `file.h`, `stdfile`, `reader` and `traversal` of `src/common`.
  The tests read the files with `Bm3dReader` (`tests/support/bm3d_file`).
- New tests: unit tests of the records (byte layout, sizes), the writer (the worked example of the
  specification byte for byte, the round trip), the reader (every error of section 11 with a
  hand-made bad file, in order; the version rule; the metadata; the content hash), SHA-256 against
  the standard's vectors, the metadata block, the compressor and the cone; integration tests of the
  output (every node decodes to its record, the metadata, the refused keys); CLI tests of
  `--metadata`; and the `golden` label: six small models built by the program whose content hashes
  are in `tests/golden/hashes.txt`, written to `BM3D_GOLDEN_DIR` (by default `<build>/golden`; the
  target `bm3d_golden_fixtures` writes them alone) for the other readers of the format. The
  determinism tests compare content hashes, and bytes between builds with the same thread count.
- `scripts/dump.py` reads a `.bm3d` file with no code of `src/format/` (every check of section 11,
  the headers of the corto streams against the index), prints it, and `dump.py compare OLD.nxz
  NEW.bm3d` compares a format 0 file with the file built from the same input node by node: the
  index, every corto stream and every texture. `scripts/compare.py` reads either format
  (`modelfile.py` is what the two readers share; `format0.py` is the reader of the Nexus
  container, kept for the comparisons).

- Every Nexus name in the code is a bm3d name; the output does not change (the byte gate is the
  same on all eight reference models). The namespace `nx` is `bm3d::detail` (the public API stays
  in `bm3d`), `NexusBuilder` is `Builder`, `NexusData` is `Reader`, `NexusFile` is `File`,
  `Extractor` is `Compressor`; `src/nxsbuild` is `src/build` and `src/nxsedit` is `src/compress`,
  with the files renamed to match (`nexusbuilder` to `builder`, `nexusdata` to `reader`,
  `extractor` to `compressor`, `nexusfile` and `stdnexusfile` to `file` and `stdfile`); the scratch
  files of a build are named `bm3d_cache_*` and `<output>.tmp.bm3d`. The licence headers of the
  imported files, the attribution to Nexus and the bytes of the container (format 0) are unchanged.
- `scripts/import-nexus.py` keeps tracing the imported files after the move: `src/NEXUS_SOURCE`
  has a `moved` section (upstream path to current path), `--check` reports a moved file as
  renamed and an edited one as modified instead of removed, and `--move OLD NEW` records a move.
  `PROVENANCE.md` has a table of the renamed files. `scripts/nxzread.py` is `scripts/format0.py`.
- `scripts/check-spdx.py` skips build directories only at the top of the repository, so that
  `src/build/` is checked.

## 0.2.0

- Eigen is gone: neither the program nor the library needs it, and `eigen3` is no longer in
  `vcpkg.json`, in the CMake files or in the CMake package. The simplification of a mesh without
  texture was its only user: it solved a 3x3 system with Eigen's `FullPivLU`. `SolveFullPivot3x3`
  (`third_party/vcg-patches/0007`) does the same operations in the same order, so the vertex it
  places is the same to the last bit; against Eigen it gave identical results, signs of zeros
  included, for 20 million quadrics (planes in general position, integer and coplanar ones, scales
  from 1e-160 to 1e160, infinities and NaNs), and the byte gate is the same on all eight reference
  models (STL, PLY and OBJ, 8 threads). The patch removes the VCGLib code that named Eigen and that
  a triangle pipeline does not call (an SVD placement option, matrix inverses, polygon principal
  components, two mesh algorithms; see `PROVENANCE.md`), and `fitting3.h`, `point_matching.h` and
  `inertia.h` are no longer taken (93 files of VCGLib instead of 96).
- The image libraries were chosen by measurement (`scripts/bench.py`: interleaved builds of one
  model with several programs, median and spread of the wall time, peak memory, size and SHA-256 of
  the file). On the large photogrammetry model (224k triangles, 72 PNG textures of 1.56
  gigapixels, `--threads 8`, three builds each, machine load 1.7 to 2.9) stb decodes the PNG
  textures 2.3% faster than libpng (median 109.7 s against 112.3 s, ranges 109.6 to 111.6 and 111.5
  to 113.0) and writes the same file (SHA-256 339f0276...a780, 358,059,008 bytes), with 6% more peak
  memory (4583 MiB against 4326): **PNG is now read with stb and the program no longer links
  libpng** (it stays in the tests, which write palette, 16 bit and interlaced PNGs with it). The
  16 bit samples are scaled to 8 bits with rounding as libpng did (stb drops the low byte) and the
  transparent gray of a gray PNG of 2 to 8 bits is still black, so the pictures are the same as
  before. The same textures as JPEG (quality 90, 4:2:0) decode as fast with stb (99.2 s against 99.0
  s, +0.1%) but into a different file (stb's inverse DCT and chroma upsampling round differently,
  350,339,840 bytes against 350,393,600), so **JPEG stays with libjpeg-turbo**, which the JPEG tiles
  of the texture cache need anyway. The program is 6% smaller (3.53 MB against 3.75 MB).
- New tests for the decoders: a gray PNG with alpha, a 16 bit PNG and a CMYK JPEG (Adobe style,
  inverted components) read to the exact pixels and built into a node texture of the expected
  color; the transparent gray of a gray PNG, a 1 bit PNG, a palette with transparent entries and an
  interlaced PNG read to the exact pixels (the same on libpng, which read them before). The
  mutation loop of the robustness tests also damages a PNG texture (a sixth of the runs, under the
  sanitizers too). The tests that used a TIFF as a convenient uncompressed picture use a BMP.
- The option `BM3D_WITH_TIFF` (on by default). Off, libtiff is not found, not linked and not
  compiled in (the program is 2.6 MB against 3.5 MB), a `.tif` texture is refused as invalid input
  (exit code 2) with a message that says this bm3d was built without TIFF support, `tiff` is a
  default feature of `vcpkg.json` that `-DBM3D_WITH_TIFF=OFF` drops from a standalone build (a
  parent project lists its own dependencies), the CMake package asks for TIFF only when it is on,
  and `ci.yml` builds and tests a Linux GCC leg with it off.
- Robustness tests (`ctest -L robustness`, `tests/robustness`): the PLY face-list bound and every
  count and index type, long header comments, garbage OBJ faces, texture coordinates with only u or
  not usable, coincident and zero-area triangles, truncated and `solid`-prefixed STL, and the pieces
  of corto that the sanitizers found at fault; and a seeded mutation loop over an OBJ, a PLY (text
  and binary) and an STL (text and binary), 500 runs by default (`BM3D_MUTATION_RUNS`,
  `BM3D_MUTATION_SEED`). Each run must end in time, not crash, report nothing to a sanitizer, and
  either build a file (exit 0) or refuse the input (exit 2) with no output left; exit 1 only when
  memory or a scratch file runs out. `ci.yml` runs 100 runs, `sanitizers.yml` 500 with ASan and UBSan
  and no suppression. Moved here from the integration tests: the PLY face list, long comment,
  coincident triangle and garbage OBJ face cases.
- Inputs that crashed or made a sanitizer report, found by the mutation loop of the new robustness
  tests and now refused with exit code 2 and a message that names the file:
  - a PLY header that ends inside the line `element vertex`, or whose element count is negative, beyond
    an int or not a number (plylib: two patches in `third_party/vcg-patches/`);
  - a PLY or OBJ texture coordinate that is a NaN, an infinity or beyond 16777216 in magnitude (the
    PLY ones were not checked, and the OBJ ones only for being finite; a huge coordinate made the
    simplification compute with infinities);
  - an OBJ face index of 19 digits or more (overflow of the parser).
  A PLY header line longer than 511 characters (a long comment) is refused with that reason, not
  with `Error: 5`, and the PLY and OBJ messages name the file.
- corto no longer has the undefined behaviour and the leak the sanitizers found in it, so the
  sanitizer workflow runs with no suppression. Five patches (`third_party/corto-patches/`, applied
  by `scripts/sync-corto.py` like the VCGLib ones): the octahedron encoding of a normal of length
  zero is (0, 0) (it divided 0 by 0 and converted the NaN to an int, which made the deltas and bit
  widths of the normals overflow); an empty array is not copied (`memcpy` of a null pointer); values are
  stored with `memcpy` instead of through unaligned pointers; the decoder's bit mask is unsigned; and
  `BitStream::reserve` frees what it replaces and allocates nothing for zero words (a node of fewer
  than 4 vertices leaked one allocation). Nodes that had a vertex whose normals add up to zero are a
  few hundred bytes smaller (those vertices cost less to store); every node reads back the same.
- Removed the code that exported a mesh as PLY or STL for debugging (`Mesh::savePly`,
  `TMesh::savePly`, `TMesh::savePlyTex`, and `Extractor::savePly`, `saveStl`, `saveUnifiedPly`
  with the code only they used) and the VCGLib export header that came with it. Output does not
  change.
- Removed MECO, the compression Nexus used before corto: the encoder and decoder
  (`src/nxszip`), the flag name and the unused error factor of the extractor. The program has
  always written corto only; flag value 0x2 stays unused in the container header. Output does not
  change.
- The program reads three formats, OBJ, PLY and STL, and says so. The extension is read in any
  case (`MODEL.OBJ` is an OBJ). A file with another extension (`.ts`, `.tsp`, `.off`, none) is
  invalid input, exit code 2, with a message that names `obj`, `ply` and `stl`; it used to be tried
  with a VCGLib importer. The loaders for Nexus' `.ts` and `.tsp` files, its colormap and the
  VCGLib importer loader are removed, and with them `TMesh::loadPly`. Output does not change.
- Removed the code paths the program never takes, and the options that nothing set:
  - point clouds: the cloud stream and kd-tree, the loaders' vertex reading, the cloud levels of the
    builder and the cloud simplification of the meshes;
  - deepzoom: nodes and textures in the files of a folder beside the container (the flag value 0x8
    stays unused in the header);
  - node textures that are the original image files, node textures rounded up to a power of two, and
    JPEG node textures (the node textures have been WebP). JPEG stays for reading input textures
    and for the texture tiles the builder spills to disk;
  - the origin, scale and vertex quantization of the loaders, which stayed at no offset, no scale
    and no quantization. The ASCII STL loader multiplied the x coordinate by the third scale
    instead of the z by it, which did nothing at a scale of 1 and is gone with the scale.
  Output does not change.
- `third_party/vcg` holds 96 files, not 123: the ones that only the removed code read are no longer
  copied (VCGLib's importers and exporters, its kd-tree and a few mesh algorithms). The files left
  are the same bytes as before.
- A vertex with a NaN, an infinity or a number beyond the range of a float as a coordinate is
  invalid input (exit code 2) in every format, with the file and the vertex or triangle in the
  message. Only OBJ refused it before; a PLY, a binary STL or an ASCII STL with one made the build
  run for ever. The PLY loader also starts each vertex it reads from zero, not from the stack: the
  alpha of the colour of a PLY that has red, green and blue and no alpha was whatever the stack
  held (0 in the files built so far).
- STL files are read by their size, not by how they start. A file of 84 + 50 n bytes, n being the
  count in its header, is binary, whatever its header says (a binary STL that begins with `solid`,
  which many programs write, was read as ASCII and gave garbage or no model); otherwise a file that
  starts with `solid` and a facet is ASCII; otherwise a longer file is binary and its n triangles
  are read, with a warning for the bytes after them; a shorter one is refused as truncated (exit
  code 2) instead of read as far as it goes. The numbers are read as little-endian floats from the
  bytes, without the unaligned loads UBSan reported. The ASCII reader takes words, not lines: any
  white space, blank lines, Windows line ends, keywords in any case and several solids in a file;
  an error names the line. A binary STL whose header holds `COLOR=` (Materialise Magics, and the
  header MeshLab writes) gives vertex colours when some triangle has a colour of its own: bit 15
  of the two bytes after a triangle set, then red in bits 0-4, green in 5-9 and blue in 10-14; the
  other triangles get the colour of the header. The bit order of VisCAM and SolidView, which is
  the opposite, is not read. The two sample STL files give the same bytes as before.
- A file of random bytes named `.stl` no longer keeps the program busy for ever. The cause was not
  the kd-tree: the search for the bounding sphere of a node (`vcg::Sphere3::CreateTight`) loops until
  its step is smaller than its radius, and with coordinates of the size of the floats (random bytes
  give them) the distances overflow, the radius becomes NaN, and the comparison is never true.
  The same model of 1e12 units across crashed in the cone of the normals instead, where the product
  of two edges overflows. A model whose bounding box is more than 1e9 units across (a city is 1e7
  millimetres) is now refused as invalid input, in every format, with its size in the message.
- PLY: the texture coordinates of a vertex are read from `u`, `v` or from `texture_u`, `texture_v`
  as well as from `s`, `t` (the first pair the file has). A colour without an `alpha` property is
  opaque, 255; the alpha was whatever the stack held (0 in the files built so far), so the
  vertices of `brighton.ply` have an alpha of 255 now, and nothing else of its output changes.
  The loader no longer takes the fractional part of the texture coordinates (`modf`): the builder
  does it for the coordinates of every format when it assigns the vertices to textures, so a
  coordinate beyond 1 gives the same model as before, and the PLY loader no longer rewrites the
  coordinate it keeps for all the faces that share a vertex.
- OBJ: `v x y z r g b` (exactly three numbers after the position) is the colour of the vertex,
  from 0 to 1 unless a component of that vertex is more than 1, then from 0 to 255; `v x y z w`
  (a weight) and any other count of numbers is not a colour. The colour of a vertex wins over the
  colour of the material (`Kd`) of the faces that use it; a vertex without one gets the colour of
  the material, or grey when the model has colours on some vertices and no material. An OBJ
  with the colours of MeshLab (`brighton_beach.obj` of the test data) used to lose them; its
  output holds them now (its geometry is as before).

## 0.1.0

First version. It is the multiresolution mesh builder of Nexus, imported from the DroneDB fork
of Nexus, with the fork's hardened loaders and its full-resolution WebP node textures, behind
the bm3d command line and library interface.

- Input: OBJ, PLY and STL.
- Output: the Nexus container, always corto-compressed. This is "format 0", and `bm3d --version`
  reports it as `bm3d 0.1.0 (format 0)`. Files of format 0 are readable by the Nexus tools; the
  `.bm3d` format starts with the first release that writes it.
- `--metadata <file.json>` is accepted and checked to be a JSON object, but the Nexus container
  has no place for it, so it is not written yet.
- VCGLib and corto are copied byte for byte from their upstream repositories at pinned commits
  (`scripts/sync-vcg.py`, `scripts/sync-corto.py`); the Nexus files are recorded with their
  hashes (`scripts/import-nexus.py`). See `PROVENANCE.md`.
- The same input gives the same file, byte for byte, whatever the run and the number of threads
  (`--threads 1` and `--threads 4` give the same bytes). The node that ends the node table was
  written as it lay in memory, so the same model built twice differed in a few bytes of that node;
  its fields now have fixed values (zero, and the radius -1 of an empty sphere). The file layout and
  everything else it holds are as before. The tests of the `determinism` label check it.
