#pragma once

#include <bitset>
#include <cstdint>
#include <cstring>
#include <span>

namespace Mesh {
inline constexpr uint32_t palette_size = 4096;
using Palette = std::bitset<palette_size>;

constexpr bool valid_weight_sum(double sum)
{
	const auto rounded = static_cast<float>(sum);
	return rounded >= 0.99f && rounded <= 1.01f;
}

struct VertexWeights {
	float weights[4];
	uint32_t indices[4];

	static VertexWeights read(const uint8_t *data)
	{
		VertexWeights row;
		std::memcpy(&row, data, sizeof(row));
		return row;
	}

	bool valid() const
	{
		double total = 0;
		for (unsigned i = 0; i < 4; ++i) {
			if (!(weights[i] >= 0 && weights[i] <= 1) || indices[i] >= palette_size)
				return false;
			total += weights[i];
		}
		return valid_weight_sum(total);
	}

	void collect(Palette &palette) const
	{
		for (unsigned i = 0; i < 4; ++i)
			if (weights[i] > 0)
				palette.set(indices[i]);
	}
};
static_assert(sizeof(VertexWeights) == 32);

inline bool active_bones(std::span<const uint8_t> data, Palette &palette, bool validated = false)
{
	if (data.empty() || data.size() % sizeof(VertexWeights))
		return false;
	for (size_t offset = 0; offset < data.size(); offset += sizeof(VertexWeights)) {
		const auto row = VertexWeights::read(data.data() + offset);
		if (!validated && !row.valid())
			return false;
		row.collect(palette);
	}
	return true;
}
}
