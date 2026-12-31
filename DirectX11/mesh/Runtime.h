#pragma once

#include "ReferenceStore.h"
#include <atomic>
#include <vector>

class CommandListState;
class TextureOverrideMatches;
struct DrawCallInfo;

namespace Mesh {
class Resources;
class Analysis;

struct Producer {
	uint64_t shader;
	View position, blend;
	uint32_t stride;
	bool operator==(const Producer &) const = default;
};

struct Input {
	Format format;
	Range range;
	std::array<View, 4> views;
	uint32_t width;
	Producer producer() const { return {format.producer, views[0], views[2], format.layout.position_stride}; }
	bool operator==(const Input &) const = default;
};

struct Ticket {
	uint64_t generation;
	uint32_t slot;
	bool operator==(const Ticket &) const = default;
};

struct BufferInput {
	View view;
	BufferLayout layout;
	Backend backend;
	uint32_t slot;
	uint64_t producer = 0;
	bool operator==(const BufferInput &) const = default;

	uint64_t feature_key() const
	{
		const auto shape = (layout.stride << 18) | (layout.offset << 10) | (layout.format << 2) | uint32_t(layout.role);
		return view.version ^ ((shape * 2654435761u) >> 16);
	}
	uint64_t binding_key() const { return (feature_key() * 1099511628211ull) ^ slot ^ producer; }
};

struct BufferDecision {
	Ticket ticket{};
	uint32_t hash = 0;
	bool terminal_miss = false;
	const BufferSelector *declared = nullptr;
	const BufferRule *learned = nullptr;
};

struct BufferCheck {
	CommandListState &state;
	uint32_t exact;
	bool explicit_only;
	TextureOverrideMatches &pending;
	const Binding *replacement = nullptr;
	BufferDecision observe(const BufferInput &input, BufferDecision *cached = nullptr);
};

BufferDecision observe_vulkan_buffer(BufferCheck &check, uint32_t slot);
BufferDecision observe_dx12_buffer(BufferCheck &check, uint32_t slot);

struct StreamPlan {
	struct Stream {
		uint32_t slot, stride;
		ID3D11Buffer *replacement;
	};
	const Input *input;
	std::array<Stream, 3> streams;
	static std::optional<StreamPlan> prepare(DrawCallInfo &call, ID3D11Device *device, ID3D11DeviceContext *context);
};

struct DrawRules {
	BindingSet bindings{};
	const Rule *indexed = nullptr;
	std::array<const Rule *, 3> streams{};
};

class Runtime {
	enum class State : uint32_t { Free, Writing, Observed, Queued, Done };
	struct Entry {
		std::atomic<State> state{};
		bool producer_blocked = false;
		bool overrides_conflict = false;
		Input input;
		DrawRules rules;
		Role source;
		uint32_t ready;
		std::atomic<uint64_t> link{};
	};
	struct Dependent {
		Entry &entry;
		Streams streams;
		Surface surface;
	};
	struct Index;
	static constexpr uint32_t entry_limit = 4096;
	std::unique_ptr<Index> index;
	std::vector<Entry> entries;
	ReferenceStore store;
	BufferStore buffers;
	std::shared_ptr<Resources> snapshots;
	std::shared_ptr<Analysis> analysis;
	std::atomic<bool> active{true};
	std::atomic<uint32_t> completed{};
	std::atomic<uint64_t> frame_snapshot{};
	std::array<uint32_t, 64> waiting;
	size_t waiting_count = 0;
	size_t peak_jobs = 0, peak_waiting = 0, dropped = 0;
	static inline std::atomic<uint64_t> active_generation{};
	static inline std::array<std::atomic<uint64_t>, 64> counts{};
	static inline std::array<std::atomic<uint64_t>, 64> skin_counts{};
	static inline std::atomic<uint32_t> watched_slots{};
	static inline std::atomic<bool> watch_index{};
	static inline std::array<std::atomic<uint32_t>, 1024> stream_slots{};
	static inline std::array<std::atomic<uint64_t>, 64> index_counts{};
	static size_t bucket(uint32_t bytes) { return (bytes * 2654435761u) >> 22; }
	bool enqueue(const std::shared_ptr<const Program> &program, uint32_t slot);
	void process(const Program &program, uint32_t slot);
	void process_buffer(const Program &program, uint32_t slot);
	void match(const Program &program, const Dependent &dependent);
	void update(const Program &program, const Reference &record);
	uint32_t visible_results();
	uint64_t buffer_link(Ticket ticket) const;

public:
	Runtime(const Program &program, const wchar_t *directory, std::shared_ptr<Resources> source);
	~Runtime();
	static void start(const std::shared_ptr<const Program> &program);
	void retire();
	static uint64_t generation() { return active_generation.load(std::memory_order_acquire); }
	static bool monitoring() { return generation() != 0; }
	static bool interested(uint32_t count)
	{
		return monitoring() &&
			(counts[(count >> 6) & 63].load(std::memory_order_relaxed) & (1ull << (count & 63)));
	}
	static bool watches_index() { return watch_index.load(std::memory_order_relaxed); }
	static uint32_t watched_streams() { return watched_slots.load(std::memory_order_relaxed); }
	static bool interested_stream(uint32_t slot, uint32_t bytes)
	{
		return stream_slots[bucket(bytes)].load(std::memory_order_relaxed) & (1u << slot);
	}
	static bool interested_index(uint32_t bytes, uint32_t width)
	{
		const auto count = width ? bytes / width : 0;
		return count && (index_counts[(count >> 6) & 63].load(std::memory_order_relaxed) & (1ull << (count & 63)));
	}
	static bool interested_skin(uint32_t vertices)
	{
		return monitoring() && (skin_counts[(vertices >> 6) & 63].load(std::memory_order_relaxed) &
			(1ull << (vertices & 63)));
	}
	void observe(const Program &program, const Input &input, DrawCallInfo &call);
	BufferDecision observe_buffer(const Program &program, const BufferInput &input, bool exact);
	bool valid_buffer(const BufferDecision &decision) const;
	bool visible_buffer(const BufferDecision &decision);
	const Input *selected(const DrawCallInfo &call) const;
	const DrawRules &rules(uint32_t slot) const { return entries[slot].rules; }
	static bool valid(Ticket ticket, uint32_t hash);
	static std::optional<Ticket> observe_skin(const Program &program, const Input &input, uint32_t applied);
	uint32_t skin_rule(const Producer &producer, uint32_t slot);
	static void submit(Ticket ticket);
};

struct Batch {
	std::array<Ticket, 64> tickets;
	size_t count = 0;
	void append(Ticket ticket);
	void submit() const;
};
}
