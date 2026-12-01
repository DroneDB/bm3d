/*
Nexus

Copyright (C) 2026 Digipa

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License (http://www.gnu.org/licenses/gpl.txt)
for more details.
*/
#ifndef BM3D_NUMERIC_H
#define BM3D_NUMERIC_H

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>

namespace bm3d::detail {

//true when a and b differ by less than a part in 100000 of the smaller one: the comparison of
//two floats that Qt has as qFuzzyCompare
inline bool fuzzyCompare(float a, float b) {
	return std::fabs(a - b) * 100000.f <= std::min(std::fabs(a), std::fabs(b));
}

//The shortest text that reads back as the same double, whatever the locale: 1200133 for that whole
//number, 0.5 for a half, an exponent only where it is shorter (2e+07); valid as a JSON number
inline std::string shortestText(double value) {
	char buffer[64];
	const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
	return std::string(buffer, result.ptr);
}

} //namespace

#endif // BM3D_NUMERIC_H
