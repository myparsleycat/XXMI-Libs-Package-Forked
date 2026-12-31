#pragma once

#include "../mesh/Inputs.h"
#include <cstdint>
#include <span>
#include <vector>

struct LodIndex {
	uint32_t hash, first, count, instances;
	uint32_t width;
	uint32_t data_hash = 0;
	bool operator==(const LodIndex &) const = default;

	bool covers(uint64_t bytes) const
	{
		return hash && count && (width == 2 || width == 4) && (uint64_t(first) + count) * width <= bytes;
	}
};

enum class LodSubmission : uint32_t { Original, Blend, Skin };

struct LodObservation {
	uint64_t generation, shader;
	LodIndex index;
	uint32_t output, uv, blend;
	uint32_t stride, uv_stride, blend_stride;
	uint32_t blend_bytes = 0;
	uint64_t position_serial = 0, pixel_shader = 0;
	Mesh::Backend backend = Mesh::Backend::Dx11;
	LodSubmission submission = LodSubmission::Original;
	uint32_t position_data = 0, uv_data = 0;
	Mesh::Slots slots{};
	uint32_t uv_bytes = 0;
	bool operator==(const LodObservation &) const = default;
};

struct LodBatch {
	static constexpr size_t limit = 512;
	std::vector<LodObservation> entries;
	bool truncated = false;

	void append(std::span<const LodObservation> events)
	{
		if (truncated)
			return;
		for (const auto &event : events) {
			// One recording is submitted in one frame. A repeated level cannot complete a round trip.
			if (!entries.empty() && entries.back() == event)
				continue;
			if (entries.size() == limit) {
				truncated = true;
				return;
			}
			entries.push_back(event);
		}
	}
};
