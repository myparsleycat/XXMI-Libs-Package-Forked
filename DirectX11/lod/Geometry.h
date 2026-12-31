#pragma once

#include "Observation.h"
#include "../mesh/Resources.h"
#include <cstdlib>

struct LodGeometry {
	static LodGeometry find(Mesh::Resources &resources, const LodObservation &entry);
	Mesh::Snapshot position, uv, blend, indices;
	uint32_t stride, uv_stride, index_width;
	uint32_t hashes[4];
	explicit operator bool() const { return position && uv && blend && indices; }
};

struct LodMeshCheck {
	enum class State { Pending, Ready, Incompatible };
	std::atomic<State> state{State::Pending};
	std::unique_ptr<void, decltype(&std::free)> weights{nullptr, std::free};

	static std::shared_ptr<LodMeshCheck> start(LodGeometry source, LodGeometry target,
		std::shared_ptr<const Mesh::Buffer> replacement);
};
