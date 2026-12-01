// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from vcg/space/rect_packer.h of VCGLib (Copyright (C) 2004-2016 Visual Computing Lab, ISTI -
// Italian National Research Council; GPL-2.0-or-later), see PROVENANCE.md.

#include "rect_packing.h"

#include <algorithm>
#include <cstddef>

namespace bm3d::detail {

namespace {

//What is taken of the container: bands of rows that are alike, from the first row to the last, each with the
//spans of columns that are taken and the rectangle that took them, from the left
class Occupancy {
public:
	struct Span {
		int begin, end; //the columns, end not included
		int id;
	};

	explicit Occupancy(int rows): rows_(rows), bands_(1) {}

	//The row after the last of a band
	int end(size_t band) const { return band + 1 < bands_.size() ? bands_[band + 1].top : rows_; }

	//The first span of the band that has a column from `column` on, null when there is none
	const Span *firstFrom(size_t band, int column) const {
		const std::vector<Span> &spans = bands_[band].spans;
		const auto found = std::upper_bound(spans.begin(), spans.end(), column,
		                                    [](int at, const Span &span) { return at < span.end; });
		return found == spans.end() ? nullptr : &*found;
	}
	//The span of the band that has the column, null when the column is free
	const Span *at(size_t band, int column) const {
		const Span *span = firstFrom(band, column);
		return span && span->begin <= column ? span : nullptr;
	}

	//Takes a rectangle, also from those that have taken a part of it
	void take(int x, int y, int width, int height, int id) {
		const size_t first = startBand(y);
		const size_t last = startBand(y + height);
		for(size_t band = first; band < last; band++)
			takeColumns(bands_[band].spans, {x, x + width, id});
	}

private:
	struct Band {
		int top = 0;
		std::vector<Span> spans;
	};

	//The band that starts at `row`, made of the one that has it; one past the last for the row after the last
	size_t startBand(int row) {
		if(row >= rows_)
			return bands_.size();
		const auto after = std::upper_bound(bands_.begin(), bands_.end(), row,
		                                    [](int at, const Band &band) { return at < band.top; });
		const size_t band = size_t(after - bands_.begin()) - 1;
		if(bands_[band].top == row)
			return band;
		Band below = bands_[band];
		below.top = row;
		bands_.insert(after, std::move(below));
		return band + 1;
	}

	static void takeColumns(std::vector<Span> &spans, const Span &taken) {
		const auto first = std::upper_bound(spans.begin(), spans.end(), taken.begin,
		                                    [](int at, const Span &span) { return at < span.end; });
		auto last = first;
		while(last != spans.end() && last->begin < taken.end)
			++last;
		//what is left of the spans it covers: the part before it and the part after it
		std::vector<Span> now;
		if(first != last && first->begin < taken.begin)
			now.push_back({first->begin, taken.begin, first->id});
		now.push_back(taken);
		if(first != last && (last - 1)->end > taken.end)
			now.push_back({taken.end, (last - 1)->end, (last - 1)->id});
		const size_t at = size_t(first - spans.begin());
		spans.erase(first, last);
		spans.insert(spans.begin() + std::ptrdiff_t(at), now.begin(), now.end());
	}

	int rows_;
	std::vector<Band> bands_;
};

//The place of a rectangle, and the rectangle that covers it and those before it
struct Place {
	vcg::Point2i corner;
	vcg::Point2i covered;
	int area = -1; //-1: there is no place
};

//The first column, up to lastColumn, where a rectangle of `size` can be put with its first row in band `top` and
//its last in band `bottom`; -1 when there is none. Those before it are as tall as it is, or taller: it is
//free when its first row and the corners of its last one are.
int freeColumn(const Occupancy &occupancy, size_t top, size_t bottom, const vcg::Point2i &size, int lastColumn,
               const std::vector<vcg::Point2i> &sizes, const std::vector<vcg::Point2i> &places) {
	for(int x = 0; x <= lastColumn;) {
		const Occupancy::Span *taken = occupancy.at(bottom, x);
		if(!taken)
			taken = occupancy.at(bottom, x + size[0] - 1);
		if(!taken) {
			taken = occupancy.firstFrom(top, x);
			if(!taken || taken->begin >= x + size[0])
				return x;
		}
		x = places[size_t(taken->id)][0] + sizes[size_t(taken->id)][0];
	}
	return -1;
}

Place findPlace(const Occupancy &occupancy, const vcg::Point2i &size, const vcg::Point2i &container,
                const vcg::Point2i &covered, const std::vector<vcg::Point2i> &sizes,
                const std::vector<vcg::Point2i> &places) {
	Place best;
	const int lastColumn = std::min(covered[0], container[0] - size[0]);
	const int lastRow = std::min(covered[1], container[1] - size[1]);
	size_t top = 0, bottom = 0;
	for(int y = 0; y <= lastRow;) {
		while(occupancy.end(top) <= y)
			top++;
		while(occupancy.end(bottom) <= y + size[1] - 1)
			bottom++;
		const int x = freeColumn(occupancy, top, bottom, size, lastColumn, sizes, places);
		if(x >= 0) {
			const vcg::Point2i now(std::max(covered[0], x + size[0]), std::max(covered[1], y + size[1]));
			const int area = now[0] * now[1];
			if(best.area == -1 || best.area > area) {
				best = {vcg::Point2i(x, y), now, area};
				//inside what is covered already: there is no better one
				if(now == covered)
					return best;
			}
		}
		//the rows until either band ends have the same column, and cover as much or more
		y = std::min(occupancy.end(top), occupancy.end(bottom) - size[1] + 1);
	}
	return best;
}

//The tallest first, then the widest; those of the same size in the order they are given
std::vector<int> packingOrder(const std::vector<vcg::Point2i> &sizes) {
	std::vector<int> order(sizes.size());
	for(size_t i = 0; i < order.size(); i++)
		order[i] = int(i);
	std::sort(order.begin(), order.end(), [&](int a, int b) {
		const vcg::Point2i &first = sizes[size_t(a)], &second = sizes[size_t(b)];
		if(first[1] != second[1])
			return first[1] > second[1];
		if(first[0] != second[0])
			return first[0] > second[0];
		return a < b;
	});
	return order;
}

} //namespace

bool packRectangles(const std::vector<vcg::Point2i> &sizes, const vcg::Point2i &container,
                    std::vector<vcg::Point2i> &places, vcg::Point2i &covered) {
	places.assign(sizes.size(), vcg::Point2i(0, 0));
	covered = vcg::Point2i(0, 0);
	Occupancy occupancy(container[1]);
	for(const int id: packingOrder(sizes)) {
		const vcg::Point2i &size = sizes[size_t(id)];
		const Place place = findPlace(occupancy, size, container, covered, sizes, places);
		if(place.area == -1)
			return false;
		places[size_t(id)] = place.corner;
		covered = place.covered;
		occupancy.take(place.corner[0], place.corner[1], size[0], size[1], id);
	}
	return true;
}

} //namespace
