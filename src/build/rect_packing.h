// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from vcg/space/rect_packer.h of VCGLib (Copyright (C) 2004-2016 Visual Computing Lab, ISTI -
// Italian National Research Council; GPL-2.0-or-later), see PROVENANCE.md.

#ifndef BM3D_RECT_PACKING_H
#define BM3D_RECT_PACKING_H

#include <vector>

#include <vcg/space/point2.h>

namespace bm3d::detail {

//Packs rectangles in a container, the tallest first, each at the place (the topmost and then the leftmost)
//that makes the rectangle that covers them all the smallest. False when they do not fit. The places are those
//of vcg::RectPacker::PackInt, which marks the cells that are taken in a grid of the container, four bytes
//for each: this keeps what is taken of each band of rows that are alike, so that it takes the memory
//of the number of rectangles and not of their area. Each side is at least 1 and less than the container's.
bool packRectangles(const std::vector<vcg::Point2i> &sizes, const vcg::Point2i &container,
                    std::vector<vcg::Point2i> &places, vcg::Point2i &covered);

} //namespace

#endif // BM3D_RECT_PACKING_H
