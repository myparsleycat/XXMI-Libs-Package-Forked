#pragma once

#include "Observation.h"
#include <atomic>
#include <cstdlib>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

using LodBytes = std::vector<uint8_t>;

struct LodGeometry {
	std::shared_ptr<const LodBytes> position, uv, blend, indices;
	uint32_t stride, uv_stride, index_width;
	uint32_t hashes[4];
	explicit operator bool() const { return position && uv && blend && indices; }
};

class LodSnapshots {
public:
	struct Usage {
		uint32_t peak_retained = 0, peak_frame_copy = 0;
		uint64_t copied = 0, rejected = 0;
	};
	void prefer(std::unordered_set<uint32_t> sizes);
	Usage usage()
	{
		std::lock_guard lock(mutex);
		return totals;
	}
	static std::shared_ptr<LodSnapshots> activate(uint32_t largest, bool mesh);
	static std::shared_ptr<LodSnapshots> active() { return current.load(); }
	static bool verifying() { return verify.load(std::memory_order_relaxed); }
	std::shared_ptr<const LodBytes> resolve(uint32_t hash, uint32_t size, uint64_t version);
	static uint32_t buffer_epoch()
	{
		return limit.load(std::memory_order_relaxed) ? epoch.load(std::memory_order_relaxed) : 0;
	}
	static void invalidate_buffers() { ++epoch; }
	static uint64_t capture(uint32_t hash, const void *data, uint64_t size)
	{
		if (size <= limit.load(std::memory_order_relaxed) && hash && data &&
		    (size >= 6 || ((size == 2 || size == 4) && verifying())))
			if (auto snapshots = current.load())
				return snapshots->keep(hash, data, uint32_t(size));
		return 0;
	}
	LodGeometry find(const LodObservation &entry);
	std::shared_ptr<const LodBytes> indices(uint32_t hash, uint32_t size);
	LodGeometry mesh(uint32_t position, uint32_t blend, uint32_t count, uint32_t stride);
private:
	std::shared_ptr<const LodBytes> block(uint32_t hash, uint64_t size);
	static inline std::atomic<uint32_t> limit;
	static inline std::atomic<uint32_t> lod_limit;
	static inline std::atomic<bool> verify;
	static inline std::atomic<uint32_t> epoch{1};
	static inline std::atomic<std::shared_ptr<LodSnapshots>> current;
	std::mutex mutex;
	struct Block {
		std::shared_ptr<const LodBytes> bytes;
		std::list<uint64_t>::iterator age;
		uint64_t version;
	};
	std::unordered_set<uint32_t> preferred;
	std::list<uint64_t> ages[2];
	auto &history(uint32_t size) { return ages[preferred.contains(size)]; }
	std::unordered_map<uint64_t, Block> contents;
	uint32_t retained = 0, frame = 0, copied = 0;
	Usage totals;
	uint64_t keep(uint32_t hash, const void *data, uint32_t size);
};

struct LodMeshCheck {
	enum class State { Pending, Ready, Incompatible };
	std::atomic<State> state{State::Pending};
	std::unique_ptr<void, decltype(&std::free)> weights{nullptr, std::free};

	static std::shared_ptr<LodMeshCheck> start(LodGeometry source, LodGeometry target,
		std::shared_ptr<const LodBytes> replacement);
};
