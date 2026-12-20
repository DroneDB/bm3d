# bm3d

bm3d is a builder, a file format and a web viewer for multiresolution 3D models. It turns a mesh
(OBJ, PLY or STL), with its textures, into one compressed file from which a viewer streams only
the detail it needs, so a model of many millions of triangles and gigapixels of texture opens in
a web page.

Status of this version (1.5.1): the builder and its command line write a `.bm3d` file, format
version 1, always corto-compressed, specified in [`docs/FORMAT.md`](docs/FORMAT.md), and the web
viewer (`bm3d-viewer`, in `web/`) reads it. Programs for Linux and Windows, the viewer package and
the source are attached to each [release](https://github.com/DroneDB/bm3d/releases).

## 1. Derived from Nexus

bm3d is derived from [Nexus](https://github.com/cnr-isti-vclab/nexus) by Federico Ponchio and
the Visual Computing Lab, ISTI-CNR, and uses [VCGLib](https://github.com/cnr-isti-vclab/vcglib)
by Paolo Cignoni and the Visual Computing Lab, ISTI-CNR, and
[corto](https://github.com/cnr-isti-vclab/corto) by Federico Ponchio. The web viewer is
based on the MIT-licensed JavaScript of Nexus. We thank the authors: the multiresolution
structure, the mesh compression and the library underneath are their work. The starting point
is the DroneDB fork of Nexus, which `PROVENANCE.md` describes together with the exact upstream
commits.

## 2. What changed

- No Qt: images, files and paths are handled with the C++ standard library and a small set of
  image libraries.
- Its own file format, version 1 (`docs/FORMAT.md`; not readable by the Nexus tools, and the magic
  number says so). Version 0.2.0 and earlier wrote the Nexus container; 1.0.0 is the first release that writes this one. The new file has offsets
  in bytes aligned to 8 instead of units of 256, a metadata block (the program and its version,
  the settings of the build, the input, and any JSON object given with `--metadata`), and a
  content hash that ignores the metadata, so that two builds of the same input have the same hash.
- Full-resolution WebP textures, sized by texels instead of capped at 1024 pixels.
- Cutout textures: a material whose `map_d` names its texture (its alpha) or a mask (its alpha, or
  its luminance) keeps the alpha in its node textures, cut at half, and the viewer draws it with an
  alpha test. The colours of faces (OBJ materials, STL faces) stay sharp along the borders between
  them, and the faces without a texture of a textured model keep their colour.
- Hardened loaders for OBJ, PLY and STL.
- Deterministic output: the same input and options give the same bytes on every platform (GCC,
  Clang and MSVC builds write the same file; the golden tests check it), and the same content hash
  (docs/FORMAT.md, section 9) with any number of threads.
- UTF-8 paths on every platform, and atomic output: the file is written under a temporary name
  and renamed only when the build succeeds.

## 3. Building

Requirements: a C++17 compiler (GCC, Clang or MSVC), CMake and [vcpkg](https://vcpkg.io). The
dependencies (libjpeg-turbo, libpng, libwebp, libtiff, stb) are listed in `vcpkg.json` and
installed by vcpkg (see Dependencies below). Point `VCPKG_ROOT` at a vcpkg checkout; when bm3d is
the top-level project it uses vcpkg's toolchain file from there.

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build

The program is `bm3d` in the build directory; a standalone build is a Release build unless you
choose another type. `CMakePresets.json` has `release` and `debug` presets
(`cmake --preset release`). `cmake --install build --prefix <dir>` installs the program; the
static library, its header and a CMake package (`find_package(bm3d)`, target `bm3d::bm3d`) come
with it in a standalone build, and are left out when bm3d is added to another CMake project with
`add_subdirectory`. In that case it uses the toolchain of that project, sets no compiler flag
and leaves the output directories alone. The options `BM3D_BUILD_TESTS` and
`BM3D_INSTALL_DEVELOPMENT` are on for a standalone build and off for a subproject.

The version is the text of `VERSION`; `vcpkg.json` repeats it and must be kept in step by hand.

`BM3D_WITH_TIFF` (on by default) reads TIFF textures with libtiff. Off, libtiff is neither found nor
linked (`-DBM3D_WITH_TIFF=OFF`; vcpkg then does not install it either, because `tiff` is a default
feature of `vcpkg.json` and the option turns the defaults off), the program is a quarter smaller, and a
`.tif` texture is refused as invalid input (exit code 2) with a message that says this bm3d was built
without TIFF support. Photogrammetry software writes PNG or JPEG textures of photos, so most uses do
not need it; the multispectral models of OpenDroneMap have TIFF textures of one band of 16 bit or
float samples. Samples wider than 8 bits hold reflectance or radiance in a small part of the range of
their type, and are stretched to 8 bits from the 2nd to the 98th percentile of the samples of every
texture of the model that are not 0 (0 is the part of an atlas no photo covers, and stays black).

### Dependencies

What reads the pictures of a model (textures are told apart by their first bytes, not by the
extension):

| Format | Library | Why |
| --- | --- | --- |
| PNG | libpng | Hands the rows out as it decodes them, so that a texture too large to be whole in memory is read a row of tiles at a time, and has no limit of 2 GiB on the decoded image (stb counts its sizes in 32 bit integers and refuses a texture of 24576 x 24576 pixels). |
| BMP, GIF, TGA | stb_image (header only, from the `stb` port) | Formats too small to need a library of their own. |
| JPEG | libjpeg-turbo | stb's JPEG decoder is as fast but not the same: its inverse DCT and chroma upsampling round differently, so the output changed. libjpeg-turbo is also needed to write the JPEG tiles the texture cache spills to disk. |
| WebP | libwebp | Reads WebP textures and writes every node texture. |
| TIFF | libtiff (optional, `BM3D_WITH_TIFF`) | The largest of the image libraries and the one few models need. |

The mesh code needs no library: corto (mesh compression) and VCGLib are in `third_party/` (VCGLib
without Eigen, see `PROVENANCE.md`).

How the decoders were chosen: `scripts/bench.py` builds a model several times with several programs,
interleaved, and prints the median wall time, the spread, the peak memory, the size of the file and
its SHA-256. A decoder is kept only if it writes the same file and the median build is at most 3%
slower. The measurements, on a 32 thread machine (NVMe disk) with `--threads 8`:

| Model | Decoder | Median | Range | Peak memory | File | Same file |
| --- | --- | --- | --- | --- | --- | --- |
| 72 PNG textures, 224k triangles, 1.56 gigapixels (5 builds each, 2026-12-18) | stb (bm3d 1.4.0) | 32.39 s | 31.85 to 32.91 s | 5097 MiB | 356,635,184 bytes | reference |
| | libpng, by rows (bm3d 1.5.0) | 29.26 s (-9.7%) | 29.21 to 29.71 s | 5219 MiB (+2.4%) | 356,635,184 bytes | yes |
| 2 PNG textures of 24576 x 24576 pixels, 352k triangles (3 builds each, 2026-12-18) | stb (bm3d 1.4.0) | refused: "too large" | | | | |
| | libpng, by rows (bm3d 1.5.0) | 20.15 s | 20.11 to 20.29 s | 4484 MiB | 97,924,226 bytes | |
| the same textures as JPEG (quality 95) (3 builds each, 2026-12-18) | libjpeg-turbo, whole (bm3d 1.4.0) | 14.86 s | 14.85 to 15.19 s | 6361 MiB | 101,748,818 bytes | reference |
| | libjpeg-turbo, by rows (bm3d 1.5.0) | 14.91 s (+0.3%) | 14.83 to 15.18 s | 4225 MiB (-34%) | 101,937,402 bytes | no (spilled tiles) |
| 72 textures as JPEG (quality 90) (3 builds each, 2026-10-26) | libjpeg-turbo | 99.0 s | 99.0 to 99.0 s | 4286 MiB | 350,393,600 bytes | reference |
| | stb | 99.2 s (+0.1%) | 99.1 to 99.2 s | 4542 MiB (+6%) | 350,339,840 bytes | no |

PNG was read by stb until 1.4.0: on 2026-10-26 stb built the first model 2.3% faster than libpng, with
the same file. stb counts the sizes of a picture in 32 bit integers and cannot read a texture whose
pixels take more than 2 GiB, so PNG went back to libpng in 1.5.0, which writes each row into the
picture, or into the tiles, as it decodes it: the first model is now built 9.7% faster than with stb,
with the same file. A texture read in rows (the second and third models: each
texture is more than 2 GB of pixels) takes one row of tiles instead of the whole picture; with JPEG
the file differs in a few node textures, because the cache spills other tiles (see the changelog). JPEG
stays with libjpeg-turbo: stb's JPEG decoder is as fast but rounds differently, so the output changed.
libpng is also the decoder of pictures that come from the user, so the robustness tests damage a PNG
texture at random, and the sanitizer workflow runs them.

## 4. Command line

    bm3d [--threads N] [--metadata <file.json>] [--progress] <in.obj|ply|stl> <out.bm3d>
    bm3d --version
    bm3d --help

- `--threads N` limits the build to N threads, from 1 to 4096. The default is one thread per core. The
  thread that runs the build is one of them, so `--threads 1` starts no other thread, and N threads
  make the nodes of a level, their textures, the levels of the texture pyramid, the tiles that are
  written to and read back from disk, the decoding of the textures and the compression of the nodes
  together. The file is the same with any number of threads (the metadata block names the number
  that built it). The memory that the threads take is bounded: the tiles and the canvases of the
  nodes in flight, and the tiles that are written and read back, are held to 64 MiB for each thread
  (at least one node is made, whatever it takes), and the textures that are decoded at the same time
  to that and an eighth more than decoding one at a time takes, which the headers of their files tell
  before they are read (at least one is). The peak of a build is meant to be at most a quarter more
  than with a single thread, and 64 MiB for each thread, and was in every model it was measured on.
- `--metadata <file.json>` is a JSON object whose members are stored in the metadata block of the
  file, after the ones bm3d writes (`generator`, `buildOptions` and `source`), in their order and
  with their values unchanged. The top-level keys `generator`, `buildOptions`, `source` and any
  that starts with `bm3d` are reserved, a key cannot be given twice, and the whole block is at
  most 1 MiB: anything else is a wrong command line (exit code 64), refused before the build starts.
- `--progress` prints a line `bm3d: progress <fraction> <phase>` to standard output each time the whole
  percent of the build changes: the fraction has four decimals, from `0.0000` to `1.0000`, and the
  phase is `reading-mesh`, `reading-textures` (only for a model with textures), `building-levels` or
  `saving`. There are at most 101 lines, the first is `0.0000 reading-mesh` and the last `1.0000
  saving`, which comes only once the output file exists: a build that fails never prints it (the
  fraction is cut to four decimals, not rounded, so 0.99996 is `0.9999`). A build that is tried again
  with smaller nodes or without textures (see the warnings on standard error) starts from
  `reading-mesh` again, and the fraction keeps its value until the new try is past it. The fraction
  comes from what the build has read and made (bytes of the mesh and of the textures, triangles of
  the levels, nodes saved), not from a clock. The option changes no exit code, and without it the
  output is what it was. Giving it twice is a wrong command line, as it is for `--threads`.
- `--version` prints `bm3d <version> (format <N>)`, for example `bm3d 1.5.1 (format 1)`.
- With the environment variable `BM3D_PROFILE=1` the build ends with a line for each of its phases
  (`profile reading-mesh: 0.187 s`, ...) in the warnings, on standard error: the wall time of the
  reading of the mesh and of the textures, of the kd-trees, of the levels and of the saving, and the time the
  threads spent in each stage of making a node, added up (`of thread time`), which is more than the
  time of the levels when they overlap. Without it (or with any other value) nothing is added.
- The output is always corto-compressed; there is no option to turn compression off.
- The input type is chosen by the extension, in any letter case.
- While it works, bm3d prints a line to standard output when it starts and then every 15 seconds
  (`bm3d: building <input> (<n> s)`), so that a supervisor can tell a long build from a hang. The
  lines of `--progress` come between them, each one whole.
- Exit codes: 0 the file was written; 1 the build failed after the input was read, or memory or
  scratch space ran out while it was read; 2 the input (the mesh or a texture its materials
  name) is missing, unreadable or cannot be parsed, a texture has a side longer than 65536 pixels, or
  the model is too far from the first vertex of the file for its parts to be told apart (see below); 64
  wrong command line.
- The output file appears only when the build succeeded.

A texture whose header says that it takes far more memory than the others of the model (any texture of
more than 2 GB of pixels, such as an atlas of 24576 x 24576 pixels, which is 2.4 GB) is read alone, and
its rows go into the tiles of the texture cache as they are decoded: what it takes is one row of tiles
of it (1024 rows of pixels) and the cache, not the whole image. The decoders of PNG and JPEG hand out
their rows as they decode them; for an interlaced PNG, a WebP, a TIFF, a BMP, a GIF and a TGA the whole
image is decoded first. A texture with a side longer than 65536 pixels (16 GiB of pixels for a square
one) is refused as invalid input: its header is damaged, or it holds far more detail than a model shows.

A model whose coordinates are far from 0, a survey in a projected system with a first vertex like
`1200133.06 8179735.03 47.5`, is built around a whole number near that first vertex: the loaders
subtract it, in double, from every position before they store a float, and the file records it as
`bm3dOrigin` in the metadata block (the position in the input is the position in the file plus the
origin; `build()` returns it as `BuildResult::origin`). An axis whose first coordinate is less than
10000 from 0 keeps its origin at 0, so a model near 0 is built as it always was. The model must be
near its first vertex, or near 0 on the axes where the first vertex is: a first vertex that is away
from the rest of the model (a stray vertex at 0 0 0 of a model at 1200133 8179735) is the reason a
model is refused as invalid input, with a message that says to move the model. A binary STL, and a
PLY whose coordinates are `float`, store positions of 32 bits, which at that distance from 0 are 0.125
apart: the build goes on with a warning that says the precision the file lost cannot be recovered.

## 5. Format and viewer

The `.bm3d` format is described in [`docs/FORMAT.md`](docs/FORMAT.md): the header, the index, the
corto payloads and WebP textures, the metadata block, the version rule and the content hash. The
C++ reader and writer are in `src/format/`; `scripts/dump.py` is a second reader, in Python, that
prints a file and checks it, and compares it with the Nexus container of the same build.

The viewer is the npm package `bm3d-viewer` in `web/` (ES modules, three.js 0.160 or later as a peer
dependency; MIT). It is not on npm: it is the file `bm3d-viewer-<version>.tgz` of each release, which
carries the bundles, the corto decoder (`corto-worker.js`, `corto.wasm`) and its licences. Install it
from the release:

    npm install https://github.com/DroneDB/bm3d/releases/download/v1.5.1/bm3d-viewer-1.5.1.tgz

then `import { Bm3dObject } from 'bm3d-viewer'` and give it the URL of a `.bm3d` file; the server
must answer HTTP Range requests. The options (where the decoder is served from, the cache) and the
build of the package are in [`web/README.md`](web/README.md).

## 6. Licences

The C++ code is distributed under GPL-3.0 (`LICENSE`): the files written for bm3d are
GPL-3.0-or-later, and the two that derive from DroneDB's libnexus (`src/api/bm3d.cpp`,
`cli/main.cpp`) are GPL-3.0-only, as libnexus is. The Nexus, VCGLib and corto sources it contains
keep their own headers and licences (`licenses/`, `NOTICE`). The web viewer is MIT (`web/LICENSE`). Where each file
comes from is in `PROVENANCE.md`. The imported sources can be checked against their upstream
commits with `scripts/sync-vcg.py --check`, `scripts/sync-corto.py --check` and
`scripts/import-nexus.py --check`.

The release archives of the program carry `LICENSE`, `NOTICE`, the licence texts of Nexus, VCGLib
and corto (`licenses/`) and the licence of each vcpkg library the program links (`licenses/ports/`).
The Linux program links libstdc++ and libgcc statically under the GCC Runtime Library Exception,
and the Windows program links the Microsoft runtime statically (`NOTICE`).
