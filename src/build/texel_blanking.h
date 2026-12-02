// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#ifndef BM3D_TEXEL_BLANKING_H
#define BM3D_TEXEL_BLANKING_H

#include <array>
#include <vector>

#include <vcg/space/point2.h>

#include "../io/image/image.h"

namespace bm3d::detail {

//The texture coordinates of the three corners of a triangle, in the texture they index
using UvTriangle = std::array<vcg::Point2f, 3>;

//The texels around the triangles that are kept as they are: bilinear filtering and the first
//mipmap levels read them along the edges of the triangles.
inline constexpr int TEXEL_MARGIN = 4;

//A node texture is packed from the bounding boxes of its pieces of texture, so most of it lies
//outside the node's triangles: texels of the model's texture that the node never draws, which
//cost as many bytes as the ones it draws. Those further than TEXEL_MARGIN texels from every triangle
//get one flat color, the mean of the others that are drawn (not cut out by their alpha). image is the node texture as stored (row 0 at the
//top, v = 1), triangles the ones of the node with their texture coordinates in that texture. lines
//are triangles whose texture coordinates are on one point or one line (the faces of a CAD export that
//pick colours out of their texture): they draw the texels their edges go through, which have no
//centre inside them.
//An image too small to have texels away from the triangles is left as it is.
void blankUndrawnTexels(Image &image, const std::vector<UvTriangle> &triangles, const std::vector<UvTriangle> &lines = {});

} //namespace

#endif // BM3D_TEXEL_BLANKING_H
