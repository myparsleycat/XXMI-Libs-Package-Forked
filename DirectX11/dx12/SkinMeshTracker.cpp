#include "SkinMeshTracker.h"
#include "Dx12CommandQueue.h"

SkinMeshTracker dx12_skin_meshes;

void SkinMeshTracker::Reset(UINT64 config)
{
	std::lock_guard lock(mutex);
	generation = config;
	producers.clear();
	associations.clear();
}

// Command lists may be recorded concurrently, reset without submission or replayed.
// Only queue submission establishes which dispatch a vertex fetch can observe.
void SkinMeshTracker::Submit(std::span<const SkinObservation> observations, ID3D12CommandQueue *queue, UINT64 order, UINT frame)
{
	std::lock_guard lock(mutex);
	for (const auto &event : observations) {
		if (event.generation != generation)
			continue;
		// A truncated recording can hide an overwrite or a conflicting UV stream.
		if (observations.size() > limit) {
			producers.clear();
			associations.clear();
			return;
		}
		if (const auto *write = std::get_if<std::optional<SkinMesh>>(&event.binding)) {
			// Producers are disjoint. Only the preceding range can straddle the start.
			auto it = producers.lower_bound(event.output_va);
			if (it != producers.begin()) {
				auto prev = std::prev(it);
				const auto &mesh = prev->second.mesh;
				if (event.output_va - prev->first < UINT64(mesh.count) * mesh.stride)
					producers.erase(prev);
			}
			while (it != producers.end() && it->first - event.output_va < event.bytes)
				it = producers.erase(it);
			if (*write && event.output_serial && producers.size() < limit)
				producers.emplace_hint(it, event.output_va, Producer{**write, event.output_serial, queue, order, frame});
			continue;
		}
		auto producer = producers.find(event.output_va);
		if (producer == producers.end())
			continue;
		const auto &source = producer->second;
		const auto &mesh = source.mesh;
		if (source.serial != event.output_serial || event.stride != mesh.stride || event.bytes != UINT64(mesh.count) * mesh.stride
		    || frame - source.frame > 1 || !Dx12QueueAfter(queue, source.queue, source.order))
			continue;
		using State = Association::State;
		const auto &uv = std::get<SkinTexcoord>(event.binding);
		auto known = associations.find(mesh);
		if (!uv.hash || uv.bytes != UINT64(mesh.count) * uv.stride) {
			if (known != associations.end() && known->second.state == State::Available)
				known->second.state = State::Unavailable;
			continue;
		}
		if (known == associations.end()) {
			if (associations.size() < limit)
				associations.emplace(mesh, Association{uv, frame});
		} else if (known->second.state == State::Conflict || !known->second.uv.SameView(uv)) {
			known->second.state = State::Conflict;
			known->second.frame = frame;
		} else {
			known->second = {uv, frame};
		}
	}
}

std::optional<SkinTexcoord> SkinMeshTracker::Lookup(const SkinMesh &mesh, UINT frame)
{
	std::lock_guard lock(mutex);
	auto found = associations.find(mesh);
	if (found == associations.end() || found->second.state != Association::State::Available ||
		frame - found->second.frame > idle_frames)
		return std::nullopt;
	return found->second.uv;
}

void SkinMeshTracker::Expire(UINT frame)
{
	std::lock_guard lock(mutex);
	std::erase_if(producers, [frame](const auto &item) { return frame - item.second.frame > 1; });
	std::erase_if(associations, [frame](const auto &item) { return frame - item.second.frame > idle_frames; });
}
