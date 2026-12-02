#pragma once

#include <cstdint>
#include <vector>

struct DHashRect {
	unsigned left, top, right, bottom;

	bool empty() const { return left >= right || top >= bottom; }
	uint64_t area() const { return uint64_t(right - left) * (bottom - top); }
	DHashRect intersect(DHashRect other) const;
	void subtract(DHashRect cut, std::vector<DHashRect> &out) const;
};
