#pragma once

#include <d3d12.h>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include "../lod/Observation.h"

struct SkinMesh {
	UINT64 source_va, source_serial, weights_va, weights_serial;
	UINT count, stride, weight_stride;
	uint32_t weights_hash;

	bool operator==(const SkinMesh &) const = default;
};

struct SkinTexcoord {
	UINT64 va, serial;
	UINT bytes, stride;
	uint32_t hash, data_hash;
	LodIndex index{};
	UINT64 index_va = 0, index_serial = 0;
	UINT index_bytes = 0;
	UINT primary_count = 0;

	bool SameView(const SkinTexcoord &other) const
	{
		return bytes == other.bytes && stride == other.stride && hash == other.hash && data_hash == other.data_hash;
	}

	bool MatchesPrimary(const SkinTexcoord &other) const
	{
		return SameView(other) && index.hash == other.index.hash && index_serial == other.index_serial &&
			index.width == other.index.width && (index.first ? index.first : index.count) == other.primary_count;
	}
};

struct SkinCacheSection {
	UINT64 source_va, source_serial, output_va, bytes;
	UINT hash;

	bool operator==(const SkinCacheSection &) const = default;
};

struct SkinDraw {
	UINT64 *hidden;
	bool position, checked;
};

struct SkinSelection {
	UINT64 dispatch;
	const UINT64 *inputs = nullptr;
};

struct SkinObservation {
	UINT64 generation, output_va, output_serial;
	UINT64 bytes;
	UINT stride;
	// A write without a mesh or skip invalidates overlapping producers.
	std::variant<std::optional<SkinMesh>, SkinTexcoord, SkinCacheSection, SkinDraw, SkinSelection> binding;
	bool skip = false;
	UINT64 pending_skin = 0;
	UINT64 *replacement = nullptr;
	struct Fingerprint {
		UINT64 generation = 0, shader = 0;
		UINT64 versions[2]{};
		UINT position = 0, position_data = 0, blend = 0, applied = 0;
		UINT uv_format = 0;
		UINT index_slot = 0, index_hash = 0;
		bool diagnostic_only = false;
		UINT64 previous_va = 0, previous_serial = 0, previous_skin = 0;
	} fingerprint;
};

class SkinMeshTracker {
	struct Producer {
		SkinObservation write;
		ID3D12CommandQueue *queue;
		UINT64 order;
		UINT frame;

		bool Expired(UINT current) const
		{
			return current - frame > (std::holds_alternative<SkinCacheSection>(write.binding) ? idle_frames : 1);
		}
	};
	struct Association {
		enum class State { Available, Unavailable, Conflict };
		SkinTexcoord uv;
		UINT frame;
		State state = State::Available;
		bool index_conflict = false;
	};
	struct Hash {
		size_t operator()(const SkinMesh &mesh) const
		{
			return size_t(mesh.source_va ^ (mesh.source_serial * 0x9e3779b97f4a7c15ull) ^ mesh.weights_va ^ mesh.weights_hash);
		}
	};

	std::mutex mutex;
	std::map<UINT64, Producer> producers;
	std::unordered_map<SkinMesh, Association, Hash> associations;
	UINT64 generation = 0;
	bool Hidden(const SkinObservation &fetch, const SkinDraw &draw, ID3D12CommandQueue *queue, UINT frame) const;
public:
	struct Evidence {
		UINT64 linked = 0, unresolved = 0, conflicts = 0, incomplete = 0;
	};
private:
	Evidence evidence;
public:
	Evidence TakeEvidence();
	static constexpr size_t limit = 4096;
	static constexpr UINT idle_frames = 60;
	void Reset(UINT64 config);
	using Observe = std::function<void(const SkinObservation &, const SkinObservation &)>;
	void Submit(std::span<const SkinObservation> observations, ID3D12CommandQueue *queue, UINT64 order, UINT frame,
		bool measure = false, const Observe &observe = {});
	void Expire(UINT frame);
	std::optional<SkinTexcoord> Lookup(const SkinMesh &mesh, UINT frame, bool *unknown = nullptr);
	std::optional<SkinTexcoord> PendingView(UINT64 output, UINT64 pending);
};

extern SkinMeshTracker dx12_skin_meshes;
