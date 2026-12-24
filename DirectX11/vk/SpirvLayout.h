#pragma once

#include <compare>
#include <cstdint>
#include <vector>

struct SpirvMatrix {
	uint32_t offset, stride, rows, columns, bits;
	bool row_major;
	struct Array {
		uint32_t count, stride;
		auto operator<=>(const Array &) const = default;
	};
	std::vector<Array> arrays;
	auto operator<=>(const SpirvMatrix &) const = default;
};
