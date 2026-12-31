#include "RayMesh.h"

#include <algorithm>

#include "Dx12CommandQueue.h"

namespace Dx12Ray {

bool Write::Overlaps(BufferSpan span) const
{
	if (resource != span.start.resource)
		return false;
	if (!bytes)
		return true;
	return address < span.start.address ? span.start.address - address < bytes : address - span.start.address < span.bytes;
}

std::array<BufferSpan, 3> RasterHistory::Part::Inputs() const
{
	auto output = geometry.vertices;
	output.address += UINT64(first) * geometry.stride;
	return {source, index_buffer, BufferSpan{output, UINT64(vertices) * geometry.stride}};
}

bool RasterHistory::Unchanged(const Entry &entry) const
{
	return std::ranges::all_of(entry.part.Inputs(), [&](const auto &span) { return writes.at(span) <= entry.version; });
}

void RasterHistory::Advance(UINT now, UINT config)
{
	if (!config || config != generation || now - frame > 2) {
		parts.clear();
		writes.clear();
		latest = version = 0;
	} else if (now != frame) {
		std::erase_if(parts, [&](const auto &entry) {
			const auto &stored = entry.second;
			return now - stored.part.last_bound.value_or(stored.frame) > 2 || !Unchanged(stored);
		});
		writes.clear();
		for (const auto &[key, entry] : parts)
			for (auto span : entry.part.Inputs())
				writes.try_emplace(span);
	}
	frame = now;
	generation = config;
}

bool RasterHistory::Begin(UINT now, UINT config, UINT64 order)
{
	Advance(now, config);
	if (!config)
		return false;
	if (order < latest) {
		parts.clear();
		writes.clear();
		return false;
	}
	latest = order;
	return true;
}

void RasterHistory::Apply(const Write &write)
{
	++version;
	for (auto it = writes.lower_bound({{write.resource, 0}, 0}); it != writes.end(); ++it) {
		const auto &start = it->first.start;
		if (start.resource != write.resource ||
				(write.bytes && start.address >= write.address && start.address - write.address >= write.bytes))
			break;
		if (write.Overlaps(it->first))
			it->second = version;
	}
}

void RasterHistory::Insert(Part part)
{
	const auto key = part.geometry;
	for (auto span : part.Inputs())
		writes.try_emplace(span);
	parts.insert_or_assign(key, Entry{std::move(part), frame, version});
}

RasterHistory::Pair RasterHistory::Resolve(Location draw, const Geometry &geometry, Range previous,
		std::optional<UINT> delayed_frame)
{
	auto rejection = [&](const Entry &entry) -> const char* {
		const auto &part = entry.part;
		const auto &build = part.build;
		if (build.order > draw.order || (build.order == draw.order && (build.index > draw.index ||
				(build.index == draw.index && build.ordinal >= draw.ordinal))) ||
				!Dx12QueueAfter(draw.queue, build.queue, build.order))
			return "pose_order";
		return Unchanged(entry) ? nullptr : "pose_overwritten";
	};
	auto it = parts.find(geometry);
	if (it == parts.end())
		return {nullptr, nullptr, "missing_build"};
	auto &entry = it->second;
	auto *current = &entry.part;
	if (auto reason = rejection(entry))
		return {nullptr, nullptr, reason};
	if (delayed_frame && (*delayed_frame != frame - 1 || current->replayed))
		return {nullptr, nullptr, "delayed_replay"};
	const bool distinct = previous.resource && previous != geometry.vertices;
	auto prior = geometry;
	prior.vertices = previous;
	auto other = distinct ? parts.find(prior) : parts.end();
	if (entry.frame != frame) {
		if (other != parts.end() && frame - other->second.frame < frame - entry.frame)
			return {nullptr, nullptr, "pose_rotated"};
		// An unchanged output can span several draws without another BLAS build.
		// Only a successful binding can extend the initial Present overlap.
		const bool recent = entry.frame == frame - 1 && frame - current->recorded_frame <= 2;
		// Without a distinct previous stream, a buffer rotation cannot be
		// ruled out beyond the initial Present overlap.
		if (current->replayed || (!recent && (!distinct || !current->last_bound || frame - *current->last_bound > 1)))
			return {nullptr, nullptr, "pose_expired"};
		return {current, nullptr};
	}
	// An extra Present between skin updates does not invalidate the explicitly
	// bound previous stream. All input ranges must still be unchanged.
	const Part *history = other != parts.end() && other->second.frame != frame && !rejection(other->second)
		? &other->second.part : nullptr;
	if (history && (current->source != history->source || current->index_buffer != history->index_buffer ||
			current->section != history->section ||
			current->first != history->first || current->vertices != history->vertices))
		history = nullptr;
	return {current, history};
}

GeometryHistory::Snapshots GeometryHistory::Submit(std::span<const Change> changes, Location submission, UINT config)
{
	Snapshots snapshots;
	if (!config || generation != config || latest > submission.order) {
		builds.clear();
		generation = config;
		if (!config || latest > submission.order)
			return snapshots;
	}
	latest = submission.order;
	size_t remaining = limit;
	auto visible = [&](const Build &build) {
		return Dx12QueueAfter(submission.queue, build.writer.queue, build.writer.order);
	};
	for (const auto &[dst, src, count, snapshot] : changes) {
		if (!dst.address) {
			builds.clear();
			continue;
		}
		UINT slots = count;
		if (src.address) {
			auto it = builds.find(src.address);
			slots = it != builds.end() && it->second.resource == src.resource && visible(it->second) ?
				it->second.count : 0;
		}
		if (slots && dst.resource) {
			if (builds.size() == limit && !builds.contains(dst.address))
				builds.clear();
			builds.insert_or_assign(dst.address, Build{dst.resource, slots, submission});
		} else
			builds.erase(dst.address);
		if (snapshot && builds.size() <= remaining) {
			auto &layout = snapshots[snapshot];
			layout.reserve(builds.size());
			remaining -= builds.size();
			for (auto &[address, build] : builds)
				if (visible(build))
					layout.push_back({{build.resource, address}, build.count});
		}
	}
	return snapshots;
}

// Only dependencies known before recording the consumer can authorize it.
// Keep the native builds and both UAV barriers adjacent through the call.
std::optional<Recording::SceneInputs> Recording::VisibilityInputs(UINT64 skin, UINT draw, UINT dispatch, UINT ordinal) const
{
	if (commands.size() != 7 || commands[3].ordinal + 3 != ordinal || commands.back().ordinal != ordinal)
		return {};
	const auto *producer = std::get_if<Skin>(&commands[0].command);
	const auto *write = std::get_if<Write>(&commands[1].command);
	const auto *surface = std::get_if<Surface>(&commands[2].command);
	if (!producer || !write || !surface || !skin || producer->pose.skin != skin ||
			producer->pose.native != surface->original.vertices || write->resource != producer->pose.native.resource ||
			write->dispatch != producer->dispatch || write->dispatch != dispatch ||
			surface->number != draw || surface->predicate || surface->unsupported || surface->auxiliary || surface->outputs.empty())
		return {};
	const auto *bottom = std::get_if<Bottom>(&commands[3].command);
	const auto *bottom_ready = std::get_if<Barrier>(&commands[4].command);
	if (!bottom || !bottom->single_build || bottom->triangle_count != 1 ||
			Triangles(*bottom).front().geometry != surface->original || !bottom->result.resource ||
			!bottom_ready || (bottom_ready->resource && bottom_ready->resource != bottom->result.resource))
		return {};
	const auto *top = std::get_if<Top>(&commands[5].command);
	const auto *top_ready = std::get_if<Barrier>(&commands[6].command);
	if (!top || !top->result.resource || !top->instances.resource || bottom->result.resource == top->result.resource ||
			!top_ready || (top_ready->resource && top_ready->resource != top->result.resource))
		return {};
	return SceneInputs{surface->original, bottom->result, *top};
}

UINT64 History::CurrentVersion(UINT64 resource) const
{
	// Unwritten resources start at version one. Zero is reserved for previous positions.
	auto it = writes.find(resource);
	return it == writes.end() ? 1 : it->second.version;
}

void History::RecycleInputs(Build &build)
{
	if (build.inputs.capacity() == 1 && single_inputs.size() < GeometryHistory::limit) {
		build.inputs.clear();
		single_inputs.push_back(std::move(build.inputs));
	}
}

void History::ClearFrame(bool continuous)
{
	if (continuous) {
		for (auto &[address, build] : builds)
			RecycleInputs(build);
	} else {
		single_inputs.clear();
		hidden_bottoms.clear();
		dependents.clear();
		hidden_slots = 0;
	}
	builds.clear();
	built_ranges.clear();
	active.reset();
	writes.clear();
	skips.clear();
	skipped_vertices.reset();
	visible.clear();
	checked_visible = 0;
}

std::map<Geometry, History::Skip>::iterator History::FindSkip(const Geometry &geometry)
{
	if (!skipped_vertices[geometry.vertices.resource % skipped_vertices.size()])
		return skips.end();
	return skips.find(geometry);
}

void History::ForgetHidden(UINT64 address)
{
	auto it = hidden_bottoms.find(address);
	if (it == hidden_bottoms.end())
		return;
	auto unlink = [&](UINT64 resource) {
		auto found = dependents.find(resource);
		if (found != dependents.end() && found->second.erase(address) && found->second.empty())
			dependents.erase(found);
	};
	unlink(it->second.result.resource);
	for (const auto &[geometry, skip] : it->second.inputs) {
		unlink(geometry.vertices.resource);
		unlink(geometry.indices.resource);
	}
	hidden_slots -= it->second.inputs.size();
	hidden_bottoms.erase(it);
}

void History::RevokeHidden(const Geometry &geometry, bool skipped)
{
	auto found = dependents.find(geometry.indices.resource);
	if (found == dependents.end())
		return;
	std::vector<UINT64> revoked;
	for (UINT64 address : found->second) {
		const auto &inputs = hidden_bottoms.at(address).inputs;
		if (std::ranges::any_of(inputs, [&](const HiddenBottom::Input &input) {
				const auto &key = input.geometry;
				if (key == geometry)
					return !skipped;
				// A rotated stream can revoke an old hide, never authorize a new one.
				return !builds.contains(address) && key.indices == geometry.indices &&
					key.width == geometry.width && key.count == geometry.count;
			}))
			revoked.push_back(address);
	}
	for (UINT64 address : revoked)
		ForgetHidden(address);
}

static bool ordered_subset(const Selection &smaller, const Selection &larger)
{
	if (smaller.runs.empty() || smaller.runs.size() >= larger.runs.size())
		return false;
	// Omitted draws shift first_primitive in the packed BLAS, but never the source index range.
	auto next = smaller.runs.begin();
	for (const auto &run : larger.runs) {
		if (!run.packed)
			return false;
		if (next != smaller.runs.end() && next->packed && next->address == run.address &&
				next->packed->key == run.packed->key)
			++next;
	}
	return next == smaller.runs.end();
}

void Match::Observe(const Surface &surface, Location submission)
{
	++passes;
	auto reject = [&] {
		conflict = true;
		selected.reset();
	};
	Selection next;
	if (surface.unsupported || (surface.outputs.empty() && !surface.skipped))
		return reject();
	next.runs.reserve(surface.outputs.size());
	for (const auto &draw : surface.outputs)
		if (!next.Add(pose, draw))
			return reject();

	if (!selected) {
		selected = std::move(next);
	} else if (*selected != next) {
		// Require nested passes in either submission order. Distinct partial passes
		// cannot validate one another just because a larger pass contains both.
		if (next.runs.size() < selected->runs.size()) {
			auto upper = std::ranges::lower_bound(subsets, next.runs.size(), {}, [](const Selection &s) { return s.runs.size(); });
			if (upper != subsets.end() && *upper == next)
				return;
			if (!ordered_subset(next, upper == subsets.end() ? *selected : *upper) ||
					(upper != subsets.begin() && !ordered_subset(*std::prev(upper), next)))
				return reject();
			subsets.insert(upper, std::move(next));
			return;
		}
		if (!ordered_subset(*selected, next))
			return reject();
		subsets.push_back(std::move(*selected));
		selected = std::move(next);
		has_base_pass = has_color_pass = false;
		replacement.reset();
		producer = color = {};
		materials.reset();
	}
	if (!surface.auxiliary) {
		has_base_pass = true;
		has_color_pass |= surface.writes_color;
	}
	if (surface.materials) {
		if (!color.queue)
			materials = surface.materials;
		else if (materials && Dx12QueueAfter(submission.queue, color.queue, color.order)) {
			auto common = std::make_shared<HitMaterials>(*materials);
			common->Merge(*surface.materials);
			materials = std::move(common);
		} else
			materials.reset();
		color = submission;
	}
	if (surface.skipped || !surface.replacement.expired()) {
		replacement = surface.replacement;
		producer = submission;
	}
}

std::vector<Scene> History::Submit(const Recording &recording, Location submission, UINT now, UINT config)
{
	std::vector<Scene> scenes;
	const bool ordered = latest <= submission.order && config && recording.generation == config;
	if (frame != now || generation != config || !ordered) {
		// A skin dispatch may be submitted before Present while its first
		// geometry consumer is submitted after it. Never carry matched draws.
		previous_inputs.clear();
		const bool continuous = ordered && generation == config;
		if (continuous && now - frame == 1) {
			if (active) {
				for (UINT64 address : active->bottoms) {
					const auto &build = builds.at(address);
					const auto &input = build.inputs.front();
					const auto &geometry = input.triangle.geometry;
					if (!input.triangle.slot && !input.mesh->conflict && input.mesh->Confirmed() &&
							CurrentVersion(geometry.vertices.resource) == input.vertex_version &&
							CurrentVersion(geometry.indices.resource) == input.mesh->index_version &&
							CurrentVersion(build.result.resource) == build.version)
						previous_inputs.emplace(build.result, PreviousInput{geometry, build.location});
				}
			}
			std::erase_if(poses, [&](const auto &entry) {
				return entry.second.frame != frame || !entry.second.meshes.empty();
			});
		} else {
			poses.clear();
		}
		ClearFrame(continuous);
		for (const auto &[resource, version] : poses)
			writes.try_emplace(resource);
		for (const auto &[result, input] : previous_inputs)
			writes.try_emplace(input.geometry.vertices.resource, WriteState{0});
		frame = now;
		generation = config;
		if (!ordered)
			return scenes;
	}
	latest = submission.order;
	std::map<std::pair<UINT, UINT64>, const Pose*> pending;
	auto after = [&](const Location &before) {
		return Dx12QueueAfter(submission.queue, before.queue, before.order);
	};
	auto watch = [&](UINT64 resource) {
		auto it = writes.find(resource);
		return it == writes.end() ? UINT64(1) : it->second.Observe();
	};
	auto find_mesh = [&](const Geometry &geometry) -> std::shared_ptr<Match> {
		auto it = poses.find(geometry.vertices.resource);
		if (it == poses.end())
			return {};
		auto &version = it->second;
		if (version.pose.native != geometry.vertices || version.pose.stride != geometry.stride || !after(version.writer))
			return {};
		auto &mesh = version.meshes[geometry];
		// An auxiliary pass can create a match before any visible draw or BLAS tracks the index buffer.
		auto serial = writes[geometry.indices.resource].Observe();
		if (!mesh || mesh->index_version != serial)
			mesh = std::make_shared<Match>(Match{version.writer, version.pose, serial});
		return mesh;
	};

	auto overwrite = [&](UINT64 address) {
		active.reset();
		if (auto old = builds.extract(address); old) {
			built_ranges.erase(old.mapped().result);
			RecycleInputs(old.mapped());
		}
		ForgetHidden(address);
	};

	for (const auto &[ordinal, command] : recording.commands) {
		submission.ordinal = ordinal;
		if (auto *skin = std::get_if<Skin>(&command)) {
			auto [it, inserted] = pending.emplace(std::pair{skin->dispatch, skin->pose.native.resource}, &skin->pose);
			if (!inserted)
				it->second = nullptr;
		} else if (auto *write = std::get_if<Write>(&command)) {
			if (active && write->resource == active->top.result.resource)
				active.reset();
			poses.erase(write->resource);
			if (!visible.empty() || !skips.empty() || !builds.empty()) {
				auto &state = writes[write->resource];
				state.visible_since = visible.size();
				++state.version;
			} else if (auto it = writes.find(write->resource); it != writes.end()) {
				++it->second.version;
			}
			if (auto affected = dependents.extract(write->resource); affected)
				for (UINT64 address : affected.mapped())
					ForgetHidden(address);
			if (!write->dispatch || pending.empty())
				continue;
			auto it = pending.find({write->dispatch, write->resource});
			if (it != pending.end() && it->second) {
				writes.try_emplace(write->resource);
				poses.emplace(write->resource, Version{submission, *it->second, now});
			}
		} else if (auto *surface = std::get_if<Surface>(&command)) {
			// A failed buffer or producer check executes the native draw, even for a requested skip.
			std::optional<Surface> native;
			if (surface->predicate && !*surface->predicate)
				surface = &native.emplace(surface->original, surface->number, std::vector<Draw>{}, true);
			const auto &geometry = surface->original;
			if (!surface->auxiliary) {
				const bool skip = !surface->unsupported && surface->skipped && surface->outputs.empty();
				if (skip) {
					skips[geometry] = {watch(geometry.vertices.resource), watch(geometry.indices.resource), submission};
					skipped_vertices[geometry.vertices.resource % skipped_vertices.size()] = true;
					checked_visible = 0;
				} else {
					visible.push_back(geometry);
				}
				if (!hidden_bottoms.empty())
					RevokeHidden(geometry, skip);
			}
			if (auto mesh = find_mesh(geometry); mesh && !mesh->conflict)
				mesh->Observe(*surface, submission);
		} else if (auto *bottom = std::get_if<Bottom>(&command)) {
			overwrite(bottom->result.address);
			if (!bottom->result.resource)
				continue;
			Build build{submission, bottom->result, 0};
			build.single = bottom->single_build;
			build.native = bottom->native;
			build.slots = bottom->geometry_count;
			if (bottom->triangle_count == 1 && !single_inputs.empty()) {
				build.inputs = std::move(single_inputs.back());
				single_inputs.pop_back();
			} else {
				build.inputs.reserve(bottom->triangle_count);
			}
			for (const auto &triangle : recording.Triangles(*bottom)) {
				const auto &geometry = triangle.geometry;
				build.inputs.push_back({triangle, find_mesh(geometry),
					watch(geometry.vertices.resource), watch(geometry.indices.resource)});
			}
			if (!build.inputs.empty()) {
				build.version = watch(bottom->result.resource);
				built_ranges.insert(bottom->result);
				builds.emplace(bottom->result.address, std::move(build));
			}
		} else if (auto *barrier = std::get_if<Barrier>(&command)) {
			if (active && (!barrier->resource || active->top.result.resource == barrier->resource) && after(active->build))
				active->barrier = submission;
			auto it = built_ranges.lower_bound({barrier->resource, 0});
			for (; it != built_ranges.end() && (!barrier->resource || it->resource == barrier->resource); ++it) {
				auto &build = builds.at(it->address);
				if (after(build.location))
					build.barrier = submission;
			}
		} else if (auto *top = std::get_if<Top>(&command)) {
			overwrite(top->result.address);
			auto &scene = scenes.emplace_back(Scene{ordinal});
			Active next{*top, submission};
			for (auto &[address, build] : builds) {
				if (!build.barrier || !after(*build.barrier) || CurrentVersion(build.result.resource) != build.version)
					continue;
				const auto start = scene.candidates.size();
				for (auto &input : build.inputs) {
					if (input.mesh && find_mesh(input.triangle.geometry) == input.mesh)
						scene.candidates.push_back({build.location, build.result, input.triangle.slot, input.mesh});
				}
				if (build.result.resource == top->result.resource || !build.slots || build.inputs.size() != build.slots)
					continue;
				next.complete.push_back(address);
				if (scene.candidates.size() - start == build.slots && (build.single || !build.native.expired()))
					next.bottoms.push_back(address);
			}
			if (top->result.resource && !top->snapshot.expired() && (!next.complete.empty() || !hidden_bottoms.empty()))
				active = std::move(next);
		} else {
			ClearFrame(false);
			poses.clear();
			previous_inputs.clear();
			pending.clear();
		}
	}
	return scenes;
}

UINT64 History::SkinWrite(Range vertices, UINT now, UINT config) const
{
	auto pose = poses.find(vertices.resource);
	if (config != generation || pose == poses.end() || pose->second.pose.native != vertices)
		return 0;
	const auto &version = pose->second;
	return now == frame || (now - version.frame == 1 && version.meshes.empty()) ? version.pose.skin : 0;
}

void History::RequestSnapshots(std::span<const UINT64> skins, const Bottom &build, UINT now, UINT config)
{
	if (now != requested_frame || config != requested_generation) {
		requested_snapshots.clear();
		requested_frame = now;
		requested_generation = config;
	}
	for (auto skin : skins)
		requested_snapshots.insert_or_assign(skin, build.native);
}

bool History::NeedsSnapshot(const Geometry &geometry, UINT64 skin, UINT now, UINT config) const
{
	// A recorded BLAS can justify saving positions before its queue submission.
	// Only submitted versions and queue dependencies participate in Resolve.
	if (now == requested_frame && config == requested_generation) {
		auto it = requested_snapshots.find(skin);
		if (it != requested_snapshots.end() && !it->second.expired())
			return true;
	}
	if (!active || now != frame || config != generation)
		return false;
	return std::ranges::any_of(active->bottoms, [&](UINT64 address) {
		const auto &build = builds.at(address);
		return !build.native.expired() && std::ranges::any_of(build.inputs, [&](const auto &input) {
			return input.triangle.geometry == geometry && input.mesh->pose.skin == skin;
		});
	});
}

void History::RememberHidden(Location consumer)
{
	// Keep ordinary draws contiguous. Only conflicting skips need a version lookup.
	auto current = [&](UINT64 resource, size_t index) {
		auto it = writes.find(resource);
		return it == writes.end() || it->second.visible_since <= index;
	};
	for (size_t i = checked_visible; i < visible.size() && !skips.empty(); ++i) {
		const auto &geometry = visible[i];
		auto skip = FindSkip(geometry);
		if (skip != skips.end() && current(geometry.vertices.resource, i) && current(geometry.indices.resource, i))
			skips.erase(skip);
	}
	checked_visible = visible.size();
	if (skips.empty())
		return;

	// Draws can arrive after both builds. Only a complete, unchanged BLAS may
	// outlive this frame, and only after its skips have reached a consumer.
	for (UINT64 bottom : active->complete) {
		const auto &build = builds.at(bottom);
		if (hidden_bottoms.contains(bottom) || CurrentVersion(build.result.resource) != build.version)
			continue;
		HiddenBottom candidate{build.result, *build.barrier};
		for (const auto &input : build.inputs) {
			const auto &geometry = input.triangle.geometry;
			auto found = FindSkip(geometry);
			if (input.triangle.slot != candidate.inputs.size() || found == skips.end() ||
					(input.mesh && input.mesh->conflict))
				break;
			const auto &draw = found->second;
			if (!Dx12QueueAfter(consumer.queue, draw.producer.queue, draw.producer.order) ||
					input.vertex_version != draw.vertex_version || input.index_version != draw.index_version ||
					CurrentVersion(geometry.vertices.resource) != draw.vertex_version ||
					CurrentVersion(geometry.indices.resource) != draw.index_version)
				break;
			candidate.inputs.push_back({geometry, draw.producer});
		}
		if (candidate.inputs.size() != build.slots || hidden_slots + build.slots > GeometryHistory::limit)
			continue;
		hidden_slots += build.slots;
		dependents[build.result.resource].insert(bottom);
		for (const auto &[geometry, skip] : candidate.inputs) {
			dependents[geometry.vertices.resource].insert(bottom);
			dependents[geometry.indices.resource].insert(bottom);
		}
		hidden_bottoms.emplace(bottom, std::move(candidate));
	}
}

std::optional<SubmittedScene> History::Resolve(Location consumer, UINT64 address, UINT now, const Recording &record,
	const std::function<bool(Range)> &live)
{
	if (!active || !generation || generation != record.generation || frame != now || latest >= consumer.order ||
			active->top.result.address != address || !active->barrier)
		return {};
	if (!Dx12QueueAfter(consumer.queue, active->barrier->queue, active->barrier->order))
		return {};
	SubmittedScene scene{active->top, active->top.snapshot.lock(), active->build};
	if (!scene.snapshot)
		return {};
	std::set<UINT64> overwritten;
	for (const auto &[ordinal, command] : record.commands) {
		if (ordinal >= consumer.ordinal)
			break;
		if (std::holds_alternative<Barrier>(command))
			continue;
		const auto *write = std::get_if<Write>(&command);
		if (!write || write->resource == active->top.result.resource)
			return {};
		overwritten.insert(write->resource);
	}

	if (!skips.empty())
		RememberHidden(consumer);
	for (auto it = hidden_bottoms.begin(); it != hidden_bottoms.end();) {
		const auto &[bottom, entry] = *it++;
		if (!live(entry.result) || std::ranges::any_of(entry.inputs, [&](const auto &input) {
				return !live(input.geometry.vertices) || !live(input.geometry.indices);
			})) {
			ForgetHidden(bottom);
			continue;
		}
		if (entry.result.resource == active->top.result.resource || overwritten.contains(entry.result.resource) ||
				!Dx12QueueAfter(active->build.queue, entry.barrier.queue, entry.barrier.order))
			continue;
		if (std::ranges::all_of(entry.inputs, [&](const auto &input) {
				return Dx12QueueAfter(consumer.queue, input.skip.queue, input.skip.order) &&
					!overwritten.contains(input.geometry.vertices.resource) &&
					!overwritten.contains(input.geometry.indices.resource);
			}))
			scene.hidden_bottoms.push_back(entry.result);
	}
	for (UINT64 bottom : active->bottoms) {
		const auto &build = builds.at(bottom);
		if (hidden_bottoms.contains(bottom))
			continue;
		if (CurrentVersion(build.result.resource) != build.version)
			return {};
		SubmittedBottom object{build.result, build.native.lock()};
		if (!build.single && !object.native)
			continue;
		bool changed = false, valid = true;
		for (const auto &[triangle, match, vertex_version, index_version] : build.inputs) {
			if (match->conflict || (match->selected && !match->Confirmed()) ||
					CurrentVersion(triangle.geometry.vertices.resource) != vertex_version ||
					CurrentVersion(triangle.geometry.indices.resource) != index_version) {
				valid = false;
				break;
			}
			auto replacement = match->replacement.lock();
			const bool hidden = match->selected && !match->selected->indices;
			if (replacement || hidden) {
				if (!Dx12QueueAfter(consumer.queue, match->producer.queue, match->producer.order))
					return {};
				changed = true;
				if (hidden)
					continue;
			} else if (!object.native) {
				valid = false;
				break;
			}
			auto materials = replacement && match->materials && Dx12QueueAfter(consumer.queue, match->color.queue, match->color.order)
				? match->materials : nullptr;
			object.parts.push_back({triangle.slot, std::move(replacement), match->producer, std::move(materials)});
		}
		if (!valid || !changed || object.parts.empty())
			continue;
		if (auto it = previous_inputs.find(build.result); it != previous_inputs.end()) {
			const auto &[prior, location] = it->second;
			auto rotated = build.inputs.front().triangle.geometry;
			rotated.vertices = prior.vertices;
			if (rotated == prior && !CurrentVersion(prior.vertices.resource) &&
					Dx12QueueAfter(consumer.queue, location.queue, location.order))
				object.alternate_positions = prior.vertices;
		}
		if (overwritten.contains(object.alternate_positions.resource))
			object.alternate_positions = {};
		if (overwritten.contains(build.result.resource) || std::ranges::any_of(build.inputs, [&](const auto &input) {
				return overwritten.contains(input.triangle.geometry.vertices.resource) ||
					overwritten.contains(input.triangle.geometry.indices.resource);
			}))
			return {};
		scene.objects.push_back(std::move(object));
	}
	if (scene.objects.size() > 1)
		std::erase_if(scene.objects, [](const SubmittedBottom &object) {
			const auto &first = object.parts.front();
			return first.slot || !first.materials || first.materials->Columns().empty() ||
				first.materials->coordinates.Channels().empty();
		});
	if (scene.objects.empty() && scene.hidden_bottoms.empty())
		return {};
	return scene;
}

}
