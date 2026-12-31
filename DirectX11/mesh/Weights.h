#pragma once

#include <cstdint>

namespace Mesh {
inline constexpr uint32_t palette_size = 4096;

constexpr bool valid_weight_sum(double sum)
{
	const auto rounded = static_cast<float>(sum);
	return rounded >= 0.99f && rounded <= 1.01f;
}
}
