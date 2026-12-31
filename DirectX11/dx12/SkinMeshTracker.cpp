#include "SkinMeshTracker.h"
#include "Dx12CommandQueue.h"
#include <utility>

SkinMeshTracker dx12_skin_meshes;

SkinMeshTracker::Evidence SkinMeshTracker::TakeEvidence()
{
	std::lock_guard lock(mutex);
	return std::exchange(evidence, Evidence{});
}

void SkinMeshTracker::Reset(UINT64 config)
{
	std::lock_guard lock(mutex);
	generation = config;
	evidence = {};
	producers.clear();
	associations.clear();
}

// Command lists may be recorded concurrently, reset without submission or replayed.
// Only queue submission establishes which dispatch a vertex fetch can observe.
void SkinMeshTracker::Submit(std::span<const SkinObservation> observations, ID3D12CommandQueue *queue, UINT64 order, UINT frame,
	bool measure, const Observe &observe)
{
	std::lock_guard lock(mutex);
	const bool truncated = observations.size() > limit;
	if (measure && truncated)
		++evidence.incomplete;
	for (const auto &event : observations) {
		if (event.replacement)
			*event.replacement = 0;
		if (const auto *draw = std::get_if<SkinDraw>(&event.binding)) {
			*draw->hidden = !truncated && event.generation == generation && Hidden(event, *draw, queue, frame);
			continue;
		}
		if (event.generation != generation)
			continue;
		// A truncated recording can hide an overwrite or a conflicting UV stream.
		if (truncated) {
			producers.clear();
			associations.clear();
			continue;
		}
		if (auto *selection = std::get_if<SkinSelection>(&event.binding); selection && selection->inputs) {
			const auto it = producers.find(event.output_va);
			if (it == producers.end() || !*selection->inputs)
				continue;
			const auto &producer = it->second;
			const auto &write = producer.write;
			const auto *dispatch = std::get_if<SkinSelection>(&write.binding);
			*event.replacement = dispatch && dispatch->dispatch == selection->dispatch &&
				write.output_serial == event.output_serial && write.bytes == event.bytes && write.stride == event.stride &&
				!producer.Expired(frame) && Dx12QueueAfter(queue, producer.queue, producer.order);
			continue;
		}
		if (!std::holds_alternative<SkinTexcoord>(event.binding)) {
			// Producers are disjoint. Only the preceding range can straddle the start.
			auto it = producers.lower_bound(event.output_va);
			const auto *mesh = std::get_if<std::optional<SkinMesh>>(&event.binding);
			const bool track = (!mesh || *mesh || event.skip) && event.output_serial;
			if (track && it != producers.end() && it->first == event.output_va && it->second.write.bytes == event.bytes) {
				it->second = {event, queue, order, frame};
				continue;
			}
			if (it != producers.begin()) {
				auto prev = std::prev(it);
				if (event.output_va - prev->first < prev->second.write.bytes)
					producers.erase(prev);
			}
			while (it != producers.end() && it->first - event.output_va < event.bytes)
				it = producers.erase(it);
			if (track && producers.size() < limit)
				producers.emplace_hint(it, event.output_va, Producer{event, queue, order, frame});
			continue;
		}
		auto producer = producers.find(event.output_va);
		if (measure)
			++evidence.unresolved;
		if (producer == producers.end())
			continue;
		const auto &source = producer->second;
		const auto *binding = std::get_if<std::optional<SkinMesh>>(&source.write.binding);
		if (!binding || !*binding || source.write.output_serial != event.output_serial || event.stride != source.write.stride || event.bytes != source.write.bytes
		    || frame - source.frame > 1 || !Dx12QueueAfter(queue, source.queue, source.order))
			continue;
		const auto &mesh = **binding;
		using State = Association::State;
		const auto &uv = std::get<SkinTexcoord>(event.binding);
		const auto &input = source.write.fingerprint;
		const auto &history = event.fingerprint;
		if (history.previous_skin) {
			const auto previous = producers.find(history.previous_va);
			if (previous == producers.end() || frame - previous->second.frame != 1 ||
			    previous->second.write.pending_skin != history.previous_skin ||
			    previous->second.write.output_serial != history.previous_serial ||
			    previous->second.write.fingerprint.generation != input.generation ||
			    !Dx12QueueAfter(queue, previous->second.queue, previous->second.order))
				continue;
		}
		const bool complete = input.generation && input.generation == event.fingerprint.generation &&
		    source.frame == frame && uv.hash && uv.bytes == UINT64(mesh.count) * uv.stride &&
		    uv.index.covers(uv.index_bytes);
		if (observe && complete)
			observe(source.write, event);
		if (input.diagnostic_only || event.fingerprint.diagnostic_only) {
			if (measure && complete) {
				--evidence.unresolved;
				++evidence.linked;
			}
			continue;
		}
		auto known = associations.find(mesh);
		if (event.replacement && event.pending_skin == source.write.pending_skin && frame == source.frame) {
			*event.replacement = known == associations.end() ? !uv.index.first :
				known->second.state == State::Available && uv.MatchesPrimary(known->second.uv);
		}
		if (!uv.hash || uv.bytes != UINT64(mesh.count) * uv.stride) {
			if (known != associations.end() && known->second.state == State::Available)
				known->second.state = State::Unavailable;
			continue;
		}
		if (known == associations.end()) {
			if (associations.size() >= limit)
				continue;
			known = associations.emplace(mesh, Association{uv, frame}).first;
		} else if (known->second.state == State::Conflict || !known->second.uv.SameView(uv)) {
			known->second.state = State::Conflict;
			known->second.frame = frame;
		} else {
			auto &previous = known->second;
			auto &known_uv = previous.uv;
			previous.frame = frame;
			previous.state = State::Available;
			known_uv.va = uv.va;
			known_uv.serial = uv.serial;
			if (uv.index.hash && !previous.index_conflict) {
				const auto primary = known_uv.primary_count;
				if (known_uv.index.hash && (known_uv.index.hash != uv.index.hash ||
				    known_uv.index.width != uv.index.width || (!uv.index.first && primary && primary != uv.index.count))) {
					previous.index_conflict = true;
					known_uv.index = {};
					known_uv.primary_count = 0;
				} else {
					known_uv = uv;
					if (!uv.primary_count)
						known_uv.primary_count = primary;
				}
			}
		}
		if (measure) {
			--evidence.unresolved;
			if (known->second.state == State::Conflict || known->second.index_conflict)
				++evidence.conflicts;
			else
				++evidence.linked;
		}
	}
}

bool SkinMeshTracker::Hidden(const SkinObservation &fetch, const SkinDraw &draw, ID3D12CommandQueue *queue, UINT frame) const
{
	auto it = producers.find(fetch.output_va);
	const SkinCacheSection *source = nullptr;
	UINT64 covered = 0;
	// Sections may arrive out of order. A draw can index the entire view.
	while (it != producers.end() && it->first == fetch.output_va + covered) {
		const auto &producer = it->second;
		const auto &write = producer.write;
		if (write.output_serial != fetch.output_serial || write.stride != fetch.stride ||
				producer.Expired(frame) || !Dx12QueueAfter(queue, producer.queue, producer.order))
			return false;
		const auto *section = std::get_if<SkinCacheSection>(&write.binding);
		if (!section)
			return !covered && write.skip && draw.position && write.bytes == fetch.bytes;
		if (!draw.checked || section->output_va != fetch.output_va || section->bytes != fetch.bytes ||
				(source && *source != *section))
			return false;
		source = section;
		covered += write.bytes;
		if (covered == fetch.bytes)
			return true;
		++it;
	}
	return false;
}

std::optional<SkinTexcoord> SkinMeshTracker::Lookup(const SkinMesh &mesh, UINT frame, bool *unknown)
{
	std::lock_guard lock(mutex);
	auto found = associations.find(mesh);
	const bool missing = found == associations.end() || frame - found->second.frame > idle_frames;
	if (unknown)
		*unknown = missing;
	if (missing || found->second.state != Association::State::Available)
		return std::nullopt;
	return found->second.uv;
}

std::optional<SkinTexcoord> SkinMeshTracker::PendingView(UINT64 output, UINT64 pending)
{
	std::lock_guard lock(mutex);
	const auto it = producers.find(output);
	if (it == producers.end() || it->second.write.pending_skin != pending || it->second.write.fingerprint.diagnostic_only)
		return std::nullopt;
	const auto &mesh = std::get<std::optional<SkinMesh>>(it->second.write.binding);
	if (!mesh)
		return std::nullopt;
	auto known = associations.find(*mesh);
	if (known == associations.end())
		return SkinTexcoord{};
	if (known->second.state != Association::State::Available || !known->second.uv.primary_count)
		return std::nullopt;
	return known->second.uv;
}

void SkinMeshTracker::Expire(UINT frame)
{
	std::lock_guard lock(mutex);
	std::erase_if(producers, [frame](const auto &item) { return item.second.Expired(frame); });
	std::erase_if(associations, [frame](const auto &item) { return frame - item.second.frame > idle_frames; });
}
