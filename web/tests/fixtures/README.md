<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (C) 2026 Digipa -->

# Fixtures of the viewer tests

Three small models in format 1, written by the bm3d command line. They are three of its golden files
(`tests/golden/` of the repository), and each `.sha256` file holds the content hash
(docs/FORMAT.md, section 9) the golden test wrote next to it:

* `terrain.bm3d`: a textured height field (a 129 x 129 grid of squares, 33 282 triangles, with a
  512 x 512 PNG texture), built into ten nodes and ten textures, with normals and colours.
* `sphere.bm3d`: a sphere of radius 1 with a colour at each vertex (a cube of 22 x 22 squares a
  face, pushed onto the sphere: 5 808 triangles), one node, no texture. At each corner of the cube
  a triangle with two equal corners and a point inside the sphere is dropped by the encoder, so
  the node holds 2 906 vertices and 5 808 triangles, fewer than the input (docs/FORMAT.md,
  section 12).
* `cutout.bm3d`: a square of two triangles whose texture (a 64 x 64 PNG with an alpha, named by the
  `map_Kd` and the `map_d` of its material) cuts out its right half: one node and one texture, a
  WebP image with an alpha of 255 on the left half and 0 on the right half.

The inputs are made by `tests/golden/golden_test.cpp` with integer arithmetic and square roots,
so the files are the same bytes on every platform. To write them again, after a change of the
builder that changes their lines in `tests/golden/hashes.txt`:

    cmake --build <build folder> --target bm3d_golden_tests
    python3 scripts/web-fixtures.py --build <build folder>

`tests/files.test.js` checks that the content hash of each fixture is its line of
`tests/golden/hashes.txt`, so fixtures that the command line would no longer write fail the tests.
Only the `generator` of the metadata, which the content hash leaves out, names the version of the
program that wrote them.

The tests also read the golden files in `BM3D_GOLDEN_DIR` (the CI builds the command line and
writes them there; by default `tests/golden/` of the repository, which holds none).

## Files of older versions

`old/` holds the files that bm3d 1.0.0 to 1.1.2 wrote, for the tests that the viewer opens what the
versions it has to read wrote (the viewer reads the files of bm3d 1.0.0 and all later ones):

* `old/terrain-1.0.0.bm3d`: the `terrain.bm3d` of the tags v1.0.0, v1.1.0, v1.1.1 and v1.1.2, which are the
  same bytes (SHA-256 `fbc447ead33f58f34499477ee9d5b6dd399adbd75b7d89b4dccbcf9f4812b030`). The terrain of
  v1.1.3 is `terrain.bm3d` here (`08b17adc98b21b97384045def03d464df66c56bdd1c143da7f2a64c8a5a34db9`).
* `sphere.bm3d` is the same file in all the tags from v1.0.0 to v1.1.3 (SHA-256
  `85d0d0d53e0e41b6279456d058109554fa7cc7bf6b214368b8bfe59710f63bb0`), so no older copy is kept.

In all of them every texture comes after all the payloads, so each node is read with two requests. The files
of `old/` are not golden files of the command line today (their lines of `tests/golden/hashes.txt` have
changed), so no `.sha256` is kept beside them.
