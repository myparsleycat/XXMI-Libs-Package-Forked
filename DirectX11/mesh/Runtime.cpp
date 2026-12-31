#include "../globals.h"
#include "../ShaderCache.h"
#include "Analysis.h"
#include "../desktop/RenderDiagnostics.h"
#include "../profiling.h"
#include "Capture.h"
#include "BufferIndex.h"
#include <algorithm>
#include <mutex>
#include <unordered_set>

namespace Mesh {
namespace {
struct Job {
	std::shared_ptr<const Program> program;
	uint32_t slot;
};
std::mutex gate;
std::array<Job, 8> queue;
size_t head = 0, pending = 0;
std::atomic<std::weak_ptr<const Program>> current;

uint64_t family(Range range)
{
	return (uint64_t(range.count) << 32) | range.first;
}

uint64_t prefix(const Digest &digest)
{
	uint64_t key;
	memcpy(&key, digest.data(), sizeof(key));
	return key;
}

uint32_t target(const Format &format, Role role)
{
	const auto slots = format.slots;
	switch (role) {
		case Role::Position: return slots.position;
		case Role::Texcoord: return slots.uv;
		case Role::Blend: return slots.blend;
		default: return UINT32_MAX;
	}
}

}

std::optional<BufferFeatures> captured_features(Analysis &analysis, const BufferInput &input,
	const Snapshot &bytes, bool keep_rows)
{
	const auto result = analysis.buffer(input.view, input.layout, bytes, keep_rows);
	if (result.reused || bytes) {
		using namespace Profiling::Spike::BufferFingerprint;
		count(result.reused ? reused : digests);
		DesktopDiagnostics::RecordBuffer(G->frame_no, Runtime::generation(), input.slot, input.view.hash,
			result.reused ? "mesh_buffer_reused" : "mesh_buffer_digest");
	}
	return result.features;
}

struct Runtime::Index {
	struct BufferEntry {
		std::atomic<State> state{};
		BufferInput input;
		Snapshot bytes;
		bool exact;
		bool recover;
		const Program::Selectors *candidates = nullptr;
		const BufferSelector *declared = nullptr;
		std::atomic<uint64_t> link{};
	};
	static constexpr uint32_t buffer_limit = 8192;
	std::vector<BufferEntry> buffers;
	BufferIndex lookup;
	std::array<size_t, 256> loaded{};

	static bool eligible(const Program &program, const BufferReference &r)
	{
		if (r.producer)
			return r.layout.role == Role::Index ? program.skin.part_hashes.contains(r.hash) :
				program.skin_hashes.contains(r.hash);
		auto it = program.buffers.find(r.hash);
		return it != program.buffers.end() && it->second.slot == r.slot && it->second.vertices == r.features.count &&
			(r.layout.role == Role::Index || it->second.stride == r.layout.stride);
	}

	void load(const Program &program, const BufferStore &store, uint32_t hash, uint32_t ready)
	{
		if (store.incomplete(hash)) {
			auto &cursor = loaded[hash >> 24];
			if (cursor == SIZE_MAX)
				return;
			cursor = SIZE_MAX;
			for (const auto &[key, binding] : program.buffers)
				if ((key >> 24) == (hash >> 24))
					lookup.invalidate(binding.slot);
			if (std::ranges::any_of(program.skin.part_hashes, [hash](auto key) { return (key >> 24) == (hash >> 24); }))
				lookup.invalidate(UINT32_MAX);
			return;
		}
		const auto &records = store.records(hash);
		for (auto &i = loaded[hash >> 24]; i < records.size(); ++i)
			if (eligible(program, records[i]))
				lookup.add(records[i], ready);
	}

	struct Location {
		uint32_t hash;
		size_t offset;
	};
	std::unordered_multimap<uint64_t, Location> candidates;
	std::unordered_multimap<uint64_t, Dependent> dependents;
	std::unordered_set<uint64_t> incomplete;
	bool incomplete_skin = false;
	std::array<std::atomic<Entry *>, 4096> producers{};
	std::array<size_t, 256> indexed{};

	explicit Index(const Program &program)
		: buffers(program.buffers.empty() && program.declared.empty() && program.skin_hashes.empty() &&
			program.skin.part_hashes.empty() ? 0 : buffer_limit)
	{
	}

	Entry *producer(const Producer &key, Entry *insert = nullptr)
	{
		const uint64_t hash = (key.position.version * 1099511628211ull ^ key.blend.version) * 1099511628211ull ^ key.shader;
		for (size_t i = 0; i < 16; ++i) {
			auto &slot = producers[(hash + i) % producers.size()];
			auto *entry = slot.load(std::memory_order_acquire);
			if (!entry) {
				if (insert)
					slot.store(insert, std::memory_order_release);
				return insert;
			}
			if (entry->input.producer() == key)
				return entry;
		}
		return nullptr;
	}

	void add(const Program &program, const ReferenceStore &store, uint32_t hash, uint32_t ready = 0)
	{
		const auto &records = store.records(hash);
		for (auto &i = indexed[hash >> 24]; i < records.size(); ++i) {
			const auto &record = records[i];
			if (record.format.compute()) {
				if (!program.skin_hashes.contains(record.hash))
					continue;
				const auto count = record.streams.vertices;
				auto &word = skin_counts[(count >> 6) & 63];
				const auto bit = 1ull << (count & 63);
				if (!(word.load(std::memory_order_relaxed) & bit)) {
					std::lock_guard lock(gate);
					if (generation() == program.generation)
						word.fetch_or(bit, std::memory_order_relaxed);
				}
			} else if (!program.rules.contains(record.hash))
				continue;
			for (auto role : {Role::Position, Role::Texcoord, Role::Blend})
				if (auto buffer = BufferReference::from_mesh(record, role); buffer && eligible(program, *buffer))
					lookup.add(*buffer, ready);
			candidates.emplace(prefix(record.surface.corners), Location{record.hash, i});
		}
	}
};

Runtime::Runtime(const Program &program, const wchar_t *directory, std::shared_ptr<Resources> source)
	: index(std::make_unique<Index>(program)),
	  entries(program.rules.empty() && program.skin_hashes.empty() ? 0 : entry_limit),
	  store(directory), buffers(directory), snapshots(std::move(source)), analysis(snapshots->analysis())
{
}

Runtime::~Runtime() = default;

void Runtime::retire()
{
	active.store(false);
	active_generation.store(0, std::memory_order_release);
}

void Runtime::start(const std::shared_ptr<const Program> &program)
{
	std::lock_guard lock(gate);
	for (auto &word : counts)
		word.store(0, std::memory_order_relaxed);
	for (auto &word : skin_counts)
		word.store(0, std::memory_order_relaxed);
	for (auto count : program->draw_counts)
		if (count)
			counts[(count >> 6) & 63].fetch_or(1ull << (count & 63), std::memory_order_relaxed);
	for (auto &word : stream_slots)
		word.store(0, std::memory_order_relaxed);
	for (auto &word : index_counts)
		word.store(0, std::memory_order_relaxed);
	for (auto count : program->index_counts)
		index_counts[(count >> 6) & 63].fetch_or(1ull << (count & 63), std::memory_order_relaxed);
	for (uint32_t slot = 0; slot < program->binding_sizes.size(); ++slot)
		for (auto size : program->binding_sizes[slot])
			stream_slots[bucket(size)].fetch_or(1u << slot, std::memory_order_relaxed);
	for (const auto &[shape, candidates] : program->declared) {
		if (shape.slot == UINT32_MAX)
			index_counts[(shape.count >> 6) & 63].fetch_or(1ull << (shape.count & 63), std::memory_order_relaxed);
		else
			stream_slots[bucket(shape.layout.stride * shape.count)].fetch_or(1u << shape.slot, std::memory_order_relaxed);
	}
	watch_index.store(program->watches_index(), std::memory_order_relaxed);
	watched_slots.store(program->watched_slots(), std::memory_order_relaxed);
	active_generation.store(program->generation, std::memory_order_release);
	current.store(program, std::memory_order_release);
	while (pending > 1) {
		auto &tail = queue[(head + pending - 1) % queue.size()];
		if (tail.program->runtime->active.load())
			break;
		tail = {};
		--pending;
	}
	if (program->mode != Mode::Disabled && !program->runtime->enqueue(program, UINT32_MAX))
		program->runtime->retire();
}

bool Runtime::enqueue(const std::shared_ptr<const Program> &program, uint32_t slot)
{
	if (pending == queue.size())
		return false;
	if (!pending && !ShaderCache::submit_worker([](PTP_CALLBACK_INSTANCE instance, void *module) {
		FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
		for (;;) {
			Job job;
			{
				std::lock_guard lock(gate);
				job = std::move(queue[head]);
			}
			auto &runtime = *job.program->runtime;
			if (runtime.active.load())
				runtime.process(*job.program, job.slot);
			std::unique_lock lock(gate);
			head = (head + 1) % queue.size();
			--pending;
			if (runtime.active.load() && runtime.waiting_count) {
				const auto next = runtime.waiting[--runtime.waiting_count];
				queue[(head + pending++) % queue.size()] = {job.program, next};
			}
			if (!pending) {
				const auto jobs = runtime.peak_jobs, waiting = runtime.peak_waiting, dropped = runtime.dropped;
				lock.unlock();
				if (job.slot != UINT32_MAX && gLogVerbosity >= LogVerbosity::INFO) {
					const auto usage = runtime.snapshots->usage();
					LogInfo("Mesh budget: generation=%llu peak_jobs=%zu peak_waiting=%zu dropped=%zu "
						"shared_copy_bytes=%llu peak_frame_bytes=%u peak_retained_bytes=%u rejected_copies=%llu\n",
						job.program->generation, jobs, waiting, dropped, usage.copied, usage.peak_frame_copy,
						usage.peak_retained, usage.rejected);
				}
				return;
			}
		}
	}))
		return false;
	queue[(head + pending++) % queue.size()] = {program, slot};
	peak_jobs = (std::max)(peak_jobs, pending);
	return true;
}

uint32_t Runtime::visible_results()
{
	auto snapshot = frame_snapshot.load(std::memory_order_acquire);
	const auto frame = G->frame_no.load(std::memory_order_relaxed);
	if (uint32_t(snapshot >> 32) != frame) {
		const auto next = (uint64_t(frame) << 32) | completed.load(std::memory_order_acquire);
		if (frame_snapshot.compare_exchange_strong(snapshot, next, std::memory_order_acq_rel))
			snapshot = next;
		else if (uint32_t(snapshot >> 32) != frame)
			return 0;
	}
	return uint32_t(snapshot);
}

uint32_t Runtime::skin_rule(const Producer &producer, uint32_t slot)
{
	const auto ready = visible_results();
	auto *entry = index->producer(producer);
	if (!entry || !active.load(std::memory_order_acquire))
		return 0;
	const auto link = entry->link.load(std::memory_order_acquire);
	return link && uint32_t(link >> 32) == slot && entry->ready <= ready ? uint32_t(link) : 0;
}

void Runtime::observe(const Program &program, const Input &input, DrawCallInfo &call)
{
	call.mesh_complete = true;
	if (entries.empty() || !active.load(std::memory_order_acquire))
		return;
	static thread_local Ticket recent{};
	const auto select = [&](uint32_t slot, State state, uint32_t snapshot) {
		auto &entry = entries[slot];
		if (state == State::Done && program.mode == Mode::Recover) {
			if (const auto link = entry.link.load(std::memory_order_acquire); link && entry.ready <= snapshot) {
				call.mesh_generation = program.generation;
				call.mesh_slot = slot;
				call.mesh_recovery = uint32_t(link);
				call.mesh_target = uint32_t(link >> 32);
				call.mesh_bindings = entry.rules.bindings.mask;
			}
		} else if (state == State::Observed) {
			call.mesh_generation = program.generation;
			call.mesh_slot = slot;
			if (entry.source != Role::Unknown) {
				call.mesh_source = input.views[size_t(entry.source)].hash;
				call.mesh_target = target(input.format, entry.source);
				call.mesh_bindings = entry.rules.bindings.mask;
			}
		}
	};
	// Inputs never change after publication. The worker can publish or revoke the decision at any time.
	if (recent.generation == program.generation && entries[recent.slot].input == input) {
		const auto snapshot = visible_results();
		return select(recent.slot, entries[recent.slot].state.load(std::memory_order_acquire), snapshot);
	}
	const auto &layout = input.format.layout;
	if (input.range.base || layout.uv_stride < (input.format.backend != Backend::Vulkan &&
	    input.format.uv_format == DXGI_FORMAT_R32G32_FLOAT ? 8u : 4u) ||
	    (input.width != 2 && input.width != 4) || !input.format.slots ||
	    (uint64_t(input.range.first) + input.range.count) * input.width > input.views[3].bytes)
		return;
	uint64_t key = family(input.range);
	for (const auto &view : input.views) {
		if (view.version <= 1 || !view.hash || !view.data || !view.bytes)
			return;
		key = (key ^ view.version) * 1099511628211ull;
	}
	key ^= key >> 32;
	// Freeze the serial worker's completed prefix at the first observation of each frame.
	// Revocations still take effect immediately through the entry's link.
	const auto snapshot = visible_results();
	for (size_t i = 0; i < 16; ++i) {
		const auto slot = uint32_t((key + i) % entry_limit);
		auto &entry = entries[slot];
		auto state = entry.state.load(std::memory_order_acquire);
		if (state == State::Free) {
			if (!entry.state.compare_exchange_strong(state, State::Writing))
				return;
			entry.input = input;
			entry.source = Role::Unknown;
			if (input.format.compute()) {
				if (program.skin_hashes.contains(input.views[2].hash))
					entry.source = Role::Blend;
				else if (program.skin_hashes.contains(input.views[0].hash))
					entry.source = Role::Position;
			}
			for (unsigned j = 0; !input.format.compute() && j < input.views.size(); ++j) {
				auto rule = program.rules.find(input.views[j].hash);
				if (rule == program.rules.end())
					continue;
				if (!rule->second.indexed() && input.format.backend != Backend::Vulkan &&
				    j < 3 && (entry.source == Role::Unknown || entry.rules.bindings.mask)) {
					const auto &binding = rule->second.bindings.front();
					if (binding.slot != target(input.format, Role(j)) ||
					    input.views[j].bytes != binding.vertices * binding.stride ||
					    (input.format.producer && Role(j) != Role::Blend)) {
						entry.state.store(State::Done, std::memory_order_release);
						return;
					}
					entry.rules.streams[j] = &rule->second;
					entry.rules.bindings.hashes[j] = rule->first;
					entry.rules.bindings.mask |= 1u << binding.slot;
					if (entry.source == Role::Unknown)
						entry.source = Role(j);
					continue;
				}
				if (entry.source != Role::Unknown || rule->second.index_count != input.range.count ||
				    rule->second.first_index != input.range.first) {
					entry.state.store(State::Done, std::memory_order_release);
					return;
				}
				entry.source = Role(j);
				entry.rules.indexed = &rule->second;
			}
			if (!input.format.compute() && (entry.source == Role::Unknown || entry.rules.bindings.mask)) {
				entry.overrides_conflict = !G->fuzzy_texture_overrides_by_dimension[D3D11_RESOURCE_DIMENSION_BUFFER].empty();
				for (size_t j = 0; j < input.views.size(); ++j) {
					if (j < entry.rules.bindings.hashes.size() && entry.rules.bindings.hashes[j])
						continue;
					if (G->mTextureOverrideMap.contains(input.views[j].hash)) {
						entry.overrides_conflict = true;
						break;
					}
				}
			}
			state = State::Observed;
			entry.state.store(state, std::memory_order_release);
		} else if (state == State::Writing)
			return;
		else if (entry.input != input)
			continue;
		recent = {program.generation, slot};
		return select(slot, state, snapshot);
	}
}

std::optional<Ticket> Runtime::observe_skin(const Program &program, const Input &input, uint32_t applied)
{
	const auto blend = input.views[2].hash, position = input.views[0].hash;
	const bool b = program.skin_hashes.contains(blend), p = program.skin_hashes.contains(position);
	if ((b && p) || applied != (b ? blend : p ? position : 0))
		return {};
	DrawCallInfo call;
	program.runtime->observe(program, input, call);
	if (!call.mesh_generation || call.mesh_recovery)
		return {};
	return Ticket{call.mesh_generation, call.mesh_slot};
}

std::optional<StreamPlan> StreamPlan::prepare(DrawCallInfo &call, ID3D11Device *device, ID3D11DeviceContext *context)
{
	const auto &program = G->mesh_program;
	if (!program || program->generation != call.mesh_generation || call.mesh_bindings != call.mesh_checked_slots ||
	    call.hunting_skip || call.skip || (!call.mesh_source && !call.mesh_recovery))
		return {};
	const auto *input = program->runtime->selected(call);
	if (!input)
		return {};
	const auto slots = input->format.slots;
	StreamPlan result{input, {{
		{slots.position, input->format.layout.position_stride, nullptr},
		{slots.uv, input->format.layout.uv_stride, nullptr},
		{slots.blend, 32, nullptr}
	}}};
	const auto &rules = program->runtime->rules(call.mesh_slot);
	for (unsigned i = 0; i < 3; ++i) {
		const auto *rule = rules.streams[i];
		if (!rule)
			continue;
		if (!matches_draw_info(&rule->sections.front(), &call))
			return {};
		const auto &binding = rule->bindings.front();
		auto &stream = result.streams[i];
		if (binding.stride != stream.stride || binding.vertices * binding.stride != input->views[i].bytes)
			return {};
		stream.replacement = binding.prepare(device, context);
		if (!stream.replacement)
			return {};
	}
	return result;
}

const Input *Runtime::selected(const DrawCallInfo &call) const
{
	const auto &entry = entries[call.mesh_slot];
	if (entry.overrides_conflict)
		return nullptr;
	if (call.mesh_source)
		return entry.source != Role::Unknown && entry.input.views[size_t(entry.source)].hash == call.mesh_source ? &entry.input : nullptr;
	const auto expected = (uint64_t(call.mesh_target) << 32) | call.mesh_recovery;
	return active.load() && entry.link.load(std::memory_order_acquire) == expected ? &entry.input : nullptr;
}

uint64_t Runtime::buffer_link(Ticket ticket) const
{
	const auto slot = ticket.slot - entries.size();
	return slot < index->buffers.size() && active.load(std::memory_order_acquire) ?
		index->buffers[slot].link.load(std::memory_order_acquire) : 0;
}

bool Runtime::valid_buffer(const BufferDecision &decision) const
{
	return decision.hash && uint32_t(buffer_link(decision.ticket)) == decision.hash;
}

bool Runtime::visible_buffer(const BufferDecision &decision)
{
	const auto link = buffer_link(decision.ticket);
	return link && uint32_t(link) == decision.hash && uint32_t(link >> 32) <= visible_results();
}

bool Runtime::valid(Ticket ticket, uint32_t hash)
{
	auto program = current.load(std::memory_order_acquire).lock();
	if (!program || program->generation != ticket.generation || !program->runtime->active.load())
		return false;
	auto &runtime = *program->runtime;
	if (ticket.slot >= runtime.entries.size())
		return runtime.valid_buffer({ticket, hash});
	const auto &entry = runtime.entries[ticket.slot];
	const auto link = entry.link.load(std::memory_order_acquire);
	return uint32_t(link) == hash && (!entry.input.format.compute() ||
		runtime.skin_rule(entry.input.producer(), uint32_t(link >> 32)) == hash);
}

void Runtime::submit(Ticket ticket)
{
	std::unique_lock lock(gate, std::try_to_lock);
	if (!lock)
		return;
	auto program = current.load(std::memory_order_acquire).lock();
	if (!program || ticket.generation != program->generation)
		return;
	auto &runtime = *program->runtime;
	if (ticket.slot >= runtime.entries.size() + runtime.index->buffers.size())
		return;
	auto *buffer = ticket.slot < runtime.entries.size() ? nullptr :
		&runtime.index->buffers[ticket.slot - runtime.entries.size()];
	auto &state = buffer ? buffer->state : runtime.entries[ticket.slot].state;
	if (!runtime.active.load() || state.load() != State::Observed)
		return;
	if (pending == queue.size()) {
		if (runtime.waiting_count == runtime.waiting.size()) {
			++runtime.dropped;
			return;
		}
		runtime.waiting[runtime.waiting_count++] = ticket.slot;
		runtime.peak_waiting = (std::max)(runtime.peak_waiting, runtime.waiting_count);
	} else if (!runtime.enqueue(program, ticket.slot))
		return;
	// Pin only accepted jobs. Unsubmitted command lists must not keep snapshots alive.
	if (buffer) {
		const auto &v = buffer->input.view;
		Profiling::Spike::BufferFingerprint::count(Profiling::Spike::BufferFingerprint::snapshots);
		buffer->bytes = runtime.snapshots->resolve(v);
	}
	state.store(State::Queued);
}

void Runtime::match(const Program &program, const Dependent &dependent)
{
	auto &entry = dependent.entry;
	const auto &format = entry.input.format;
	const auto &range = entry.input.range;
	uint64_t selected = 0;
	DrawRules rules;
	bool blocked = format.compute() ? index->incomplete_skin : index->incomplete.contains(family(range)) ||
		(format.backend != Backend::Vulkan && index->incomplete.contains(0));
	const auto [begin, end] = index->candidates.equal_range(prefix(dependent.surface.corners));
	for (auto it = begin; !blocked && it != end; ++it) {
		const auto location = it->second;
		const auto &stored = store.records(location.hash)[location.offset];
		if (stored.format != format || stored.range != range || stored.surface != dependent.surface)
			continue;
		if (format.compute()) {
			const auto &a = stored.streams;
			const auto &b = dependent.streams;
			if (a.vertices != b.vertices || a.positions != b.positions || a.uv != b.uv || a.influences != b.influences)
				continue;
			const auto link = (uint64_t(target(format, stored.role)) << 32) | stored.hash;
			if ((stored.role != Role::Blend && stored.role != Role::Position) || stored.bindings.mask ||
			    (selected && selected != link))
				blocked = true;
			selected = link;
			continue;
		}
		if (stored.streams != dependent.streams)
			continue;
		const auto &rule = program.rules.at(stored.hash);
		if (rule.indexed() && (rule.index_count != range.count || rule.first_index != range.first))
			continue;
		const auto compatible = [&](const Binding &binding) {
			if (format.producer && binding.slot != format.slots.blend)
				return false;
			const auto stride = binding.slot == format.slots.position ? format.layout.position_stride :
				binding.slot == format.slots.uv ? format.layout.uv_stride : binding.slot == format.slots.blend ? 32u : 0u;
			return binding.stride == stride && binding.vertices == dependent.streams.vertices;
		};
		if (stored.bindings.mask) {
			for (unsigned i = 0; i < 3; ++i) {
				if (!stored.bindings.hashes[i])
					continue;
				auto found = program.rules.find(stored.bindings.hashes[i]);
				if (found == program.rules.end() || found->second.indexed() ||
				    found->second.bindings.front().slot != target(format, Role(i)) ||
				    !compatible(found->second.bindings.front()))
					blocked = true;
				else
					rules.streams[i] = &found->second;
			}
		} else if (!rule.indexed() || !std::ranges::all_of(rule.bindings, compatible)) {
			blocked = true;
		} else
			rules.indexed = &rule;
		const auto link = (uint64_t(target(format, stored.role)) << 32) | stored.hash;
		if (selected && (selected != link || rules.bindings != stored.bindings))
			blocked = true;
		rules.bindings = stored.bindings;
		selected = link;
	}
	if (!active.load())
		return;
	// References only accumulate in one generation. A published set can be revoked, never edited.
	if (format.compute()) {
		LogInfo("Mesh skin candidate: %s, reference=%08x, observed=%08x, range=%u+%u\n",
			blocked ? "blocked" : selected ? "unique" : "miss", uint32_t(selected),
			entry.input.views[2].hash, range.first, range.count);
		if (program.mode != Mode::Recover)
			return;
		if (selected && !blocked) {
			const auto rule = program.skin.rules.find(uint32_t(selected));
			blocked = rule == program.skin.rules.end() || rule->second.stride != format.layout.position_stride ||
				rule->second.uv_stride != format.layout.uv_stride;
		}
		if (selected || blocked) {
			auto *first = index->producer(entry.input.producer(), &entry);
			if (!first)
				return;
			if (blocked || first->producer_blocked ||
			    (first != &entry && first->link.load(std::memory_order_relaxed) != selected)) {
				first->producer_blocked = true;
				first->link.store(0, std::memory_order_release);
				blocked = true;
			}
		}
	}
	if (!blocked && selected && !entry.link.load(std::memory_order_relaxed)) {
		entry.rules = rules;
		entry.ready = completed.load(std::memory_order_relaxed) + 1;
	}
	entry.link.store(blocked ? 0 : selected, std::memory_order_release);
	LogInfo("Mesh decision: %s, source=%08x, range=%u+%u\n",
		blocked ? "blocked" : selected ? "unique" : "miss", uint32_t(selected), range.first, range.count);
}

void Runtime::update(const Program &program, const Reference &record)
{
	const auto shard = record.hash >> 24;
	const auto before = index->indexed[shard];
	if (!store.learn(record))
		return;
	if (store.incomplete(record.hash)) {
		for (const auto &[hash, binding] : program.buffers)
			if ((hash >> 24) == shard)
				index->lookup.invalidate(binding.slot);
		for (auto hash : program.skin_hashes)
			if ((hash >> 24) == shard)
				index->incomplete_skin = true;
		for (auto &[hash, rule] : program.rules)
			if ((hash >> 24) == shard)
				index->incomplete.insert(family({rule.first_index, rule.index_count, 0}));
		for (const auto &[key, dependent] : index->dependents) {
			auto &entry = dependent.entry;
			if ((entry.input.format.compute() && index->incomplete_skin) ||
			    index->incomplete.contains(family(entry.input.range)) ||
			    (entry.input.format.backend != Backend::Vulkan && index->incomplete.contains(0)))
				entry.link.store(0, std::memory_order_release);
		}
		return;
	}
	index->add(program, store, record.hash, completed.load(std::memory_order_relaxed) + 1);
	const auto &records = store.records(record.hash);
	for (size_t i = before; i < records.size(); ++i) {
		auto [it, end] = index->dependents.equal_range(prefix(records[i].surface.corners));
		for (; it != end; ++it)
			match(program, it->second);
	}
}

BufferDecision Runtime::observe_buffer(const Program &program, const BufferInput &input, bool exact)
{
	const auto &v = input.view;
	const auto &layout = input.layout;
	if (index->buffers.empty() || !active.load(std::memory_order_acquire) || v.version <= 1 || !v.hash || !v.data || !v.bytes)
		return {};
	const bool index_buffer = layout.role == Role::Index;
	const auto key = input.binding_key();
	for (unsigned i = 0; i < 16; ++i) {
		const auto slot = uint32_t((key + i) % Index::buffer_limit);
		auto &entry = index->buffers[slot];
		auto state = entry.state.load(std::memory_order_acquire);
		const Ticket ticket{program.generation, uint32_t(entries.size()) + slot};
		if (state == State::Free) {
			// Keep uninteresting layouts out of the finite version table. A
			// different draw filter or hash cannot change layout eligibility.
			struct RejectedLayout {
				uint64_t generation;
				BufferLayout layout;
				uint32_t bytes, slot;
			};
			static thread_local std::array<RejectedLayout, 128> rejected{};
			const auto shape = bucket(v.bytes) ^ input.slot ^ layout.format ^ layout.offset ^ layout.stride;
			auto *miss = !exact && !input.producer && program.declares(input.slot) ?
				&rejected[shape % rejected.size()] : nullptr;
			if (miss && miss->generation == program.generation &&
			    miss->slot == input.slot && miss->bytes == v.bytes && miss->layout == layout)
				return {.terminal_miss = !program.buffers.contains(v.hash)};
			if (!layout.valid() || v.bytes % layout.stride)
				return {};
			const auto count = v.bytes / layout.stride;
			const Program::Selectors *candidates = nullptr;
			bool recover = false;
			if (exact) {
				if (!Index::eligible(program, {0, input.producer, v.hash, input.backend, layout, {{}, count}, input.slot}))
					return {};
			} else {
				if (miss) {
					auto it = program.declared.find({input.slot, layout, count});
					if (it != program.declared.end())
						candidates = &it->second;
				}
				// An explicit selector already passed the draw's normal lookup.
				// Learned aliases must still avoid every configured hash.
				const bool eligible = program.mode == Mode::Recover && (input.producer ||
					(index_buffer ? program.index_counts.contains(count) :
					 input.slot < 32 && program.binding_sizes[input.slot].contains(v.bytes)));
				if (!candidates && !eligible && miss)
					*miss = {program.generation, layout, v.bytes, input.slot};
				recover = eligible && !G->mTextureOverrideMap.contains(v.hash);
				if (!candidates && !recover) {
					if (miss)
						DesktopDiagnostics::RecordBuffer(G->frame_no, program.generation, input.slot, v.hash, "mesh_buffer_no_selector");
					return {.terminal_miss = miss && !eligible && !program.buffers.contains(v.hash)};
				}
				visible_results();
			}
			if (!entry.state.compare_exchange_strong(state, State::Writing))
				return {};
			entry.input = input;
			entry.exact = exact;
			entry.recover = recover;
			entry.candidates = candidates;
			Profiling::Spike::BufferFingerprint::count(Profiling::Spike::BufferFingerprint::requests);
			entry.state.store(State::Observed, std::memory_order_release);
			return {ticket};
		}
		if (state == State::Writing)
			return {};
		if (entry.input != input || entry.exact != exact)
			continue;
		if (!exact && (state == State::Observed || state == State::Queued))
			visible_results();
		if (state == State::Observed)
			return {ticket};
		if (state == State::Done && !exact) {
			const auto link = entry.link.load(std::memory_order_acquire);
			if (link && uint32_t(link >> 32) <= visible_results()) {
				if (entry.declared)
					Profiling::Spike::BufferFingerprint::count(Profiling::Spike::BufferFingerprint::hits);
				return {ticket, uint32_t(link), false, entry.declared};
			}
			if (!link && entry.candidates && !entry.recover && !program.buffers.contains(v.hash))
				return {.terminal_miss = true};
		}
		return {};
	}
	return {};
}

void Runtime::process_buffer(const Program &program, uint32_t slot)
{
	auto &entry = index->buffers[slot];
	const auto &input = entry.input;
	const auto &v = input.view;
	auto data = std::move(entry.bytes);
	auto features = captured_features(*analysis, input, data, !program.rules.empty() || !program.skin_hashes.empty());
	if (!features)
		DesktopDiagnostics::RecordBuffer(G->frame_no, program.generation, input.slot, v.hash,
			data ? "mesh_buffer_invalid" : "mesh_buffer_evicted");
	if (features && active.load()) {
		const BufferReference record{0, input.producer, v.hash, input.backend, input.layout, *features, input.slot};
		const uint32_t ready = completed.load(std::memory_order_relaxed) + 1;
		if (entry.exact) {
			if (buffers.learn(record))
				index->load(program, buffers, v.hash, ready);
		} else {
			const uint32_t *selector = nullptr;
			if (entry.candidates) {
				auto it = entry.candidates->find(features->digest);
				if (it != entry.candidates->end())
					selector = &it->second;
			}
			if (selector && *selector) {
				entry.declared = &program.selectors[*selector - 1];
				entry.link.store((uint64_t(ready) << 32) | *selector, std::memory_order_release);
			} else if (!selector && entry.recover)
				index->lookup.resolve(record, ready, entry.link);
			if (entry.candidates)
				DesktopDiagnostics::RecordBuffer(G->frame_no, program.generation, input.slot, v.hash,
					entry.declared ? "mesh_buffer_selected" : selector ? "mesh_buffer_conflict" : "mesh_buffer_mismatch");
			LogInfo(entry.declared ? "Buffer decision: role=%u hash=%08x selector=%u\n" :
				"Buffer decision: role=%u hash=%08x resolved=%08x\n",
				uint32_t(input.layout.role), v.hash, uint32_t(entry.link.load()));
		}
	}
	entry.state.store(State::Done, std::memory_order_release);
	completed.fetch_add(1, std::memory_order_release);
}

void Runtime::process(const Program &program, uint32_t slot)
{
	if (slot == UINT32_MAX) {
		store.open(program);
		buffers.open(program);
		for (auto &[hash, binding] : program.buffers)
			index->load(program, buffers, hash, 0);
		for (auto hash : program.skin_hashes)
			index->load(program, buffers, hash, 0);
		for (auto hash : program.skin.part_hashes)
			index->load(program, buffers, hash, 0);
		for (auto hash : program.skin_hashes) {
			if (store.incomplete(hash))
				index->incomplete_skin = true;
			else
				index->add(program, store, hash);
		}
		for (auto &[hash, rule] : program.rules) {
			if (store.incomplete(hash)) {
				index->incomplete.insert(family({rule.first_index, rule.index_count, 0}));
				if (auto binding = program.buffers.find(hash); binding != program.buffers.end())
					index->lookup.invalidate(binding->second.slot);
			} else
				index->add(program, store, hash);
		}
		return;
	}
	if (slot >= entries.size())
		return process_buffer(program, slot - uint32_t(entries.size()));
	auto &entry = entries[slot];
	auto &input = entry.input;
	const auto &ib = input.views[3];
	const auto &views = input.views;
	auto points = analysis->mesh(*snapshots, views, input.format.layout, input.width, input.range);
	const DesktopProtocol::LodDiagnostic diagnostic{program.generation, input.format.producer, ib.hash, 0,
		views[1].hash, views[2].hash};
	if (points) {
		if (points->decoded_bytes)
			LogInfo("Mesh streams: decoded %u vertices, %zu new bytes\n", points->streams.vertices, points->decoded_bytes);
		if (auto &surface = points->surface; surface && active.load()) {
			if (entry.source != Role::Unknown) {
				const auto hash = views[size_t(entry.source)].hash;
				update(program, {0, hash, entry.source, input.format, input.range, points->streams, *surface, entry.rules.bindings});
				if (input.format.compute() && program.skin.rules.contains(hash) &&
				    program.skin.part_hashes.contains(ib.hash)) {
					const BufferLayout layout{Role::Index, input.width};
					const auto features = input.range.covers(ib.bytes, input.width) ?
						BufferFeatures{surface->indices, surface->count} :
						analysis->buffer(ib, layout, snapshots->resolve(ib), false).features;
					if (features && buffers.learn(
					    {0, input.format.producer, ib.hash, input.format.backend, layout, *features, UINT32_MAX}))
						index->load(program, buffers, ib.hash, completed.load(std::memory_order_relaxed) + 1);
				}
				if (input.format.compute())
					DesktopDiagnostics::RecordMesh(G->frame_no, "mesh_reference_analyzed", diagnostic);
			} else {
				const auto it = index->dependents.emplace(prefix(surface->corners),
					Dependent{entry, points->streams, *surface});
				match(program, it->second);
			}
		} else if (input.format.compute() && active.load()) {
			DesktopDiagnostics::RecordMesh(G->frame_no, "mesh_invalid_range", diagnostic);
			LogInfo("Mesh skin uploads: invalid index range %u+%u for %08x\n",
				input.range.first, input.range.count, input.views[2].hash);
		}
	} else if (input.format.compute()) {
		const auto bytes = snapshots->resolve(ib);
		if (DesktopDiagnostics::active.load(std::memory_order_relaxed) & 2) {
			const auto missing = [&](const View &v) { return !snapshots->resolve(v); };
			DesktopDiagnostics::RecordMesh(G->frame_no, !bytes ? "mesh_index_evicted" :
				missing(views[0]) ? "mesh_position_evicted" : missing(views[1]) ? "mesh_uv_evicted" :
				missing(views[2]) ? "mesh_blend_evicted" : "mesh_unsupported_layout", diagnostic);
		}
		LogInfo("Mesh skin uploads: unavailable %s for %08x\n",
			bytes ? "vertex data or unsupported layout" : "index data", input.views[2].hash);
	}
	entry.state.store(State::Done, std::memory_order_release);
	completed.fetch_add(1, std::memory_order_release);
}

void Batch::append(Ticket ticket)
{
	// Each ticket proves one complete input. Leave excess observations
	// pending so the next recording can submit them as earlier jobs finish.
	if (count < tickets.size() && std::find(tickets.begin(), tickets.begin() + count, ticket) == tickets.begin() + count)
		tickets[count++] = ticket;
}

void Batch::submit() const
{
	for (size_t i = 0; i < count; ++i)
		Runtime::submit(tickets[i]);
}
}
