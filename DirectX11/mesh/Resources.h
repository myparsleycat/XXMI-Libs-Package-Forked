#pragma once

#include "Inputs.h"
#include "Weights.h"
#include <array>
#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Mesh {
using Buffer = std::vector<uint8_t>;
class Analysis;

class Upload {
	friend class Analysis;
	std::shared_ptr<uint8_t[]> bytes;
	mutable std::atomic<bool> valid_weights{};
	mutable std::once_flag palette_once;
	mutable std::unique_ptr<Palette> bones;

public:
	using Copy = void (*)(uint8_t *, const uint8_t *, size_t);
	const UploadId id;
	Upload(UploadId id, const uint8_t *source, Copy copy);
	const uint8_t *data() const { return bytes.get(); }
	size_t size() const { return id.bytes; }
	const uint8_t *begin() const { return data(); }
	const uint8_t *end() const { return data() + size(); }
	const Palette *palette() const;
};

using Snapshot = std::shared_ptr<const Upload>;

struct ResourceRequirements {
	uint32_t geometry_limit = 0;
	bool verify = false;
	std::unordered_set<uint32_t> preferred;
};

class Resources {
public:
	struct Usage {
		uint32_t peak_retained = 0, peak_frame_copy = 0;
		uint64_t copied = 0, rejected = 0;
	};
	struct Content {
		uint32_t hash;
		uint64_t size;
	};

	static std::shared_ptr<Resources> configure(ResourceRequirements requirements);
	static std::shared_ptr<Resources> active() { return current.load(std::memory_order_acquire); }
	static bool verifying() { return verify.load(std::memory_order_relaxed); }
	static uint32_t buffer_epoch()
	{
		return limit.load(std::memory_order_relaxed) ? epoch.load(std::memory_order_relaxed) : 0;
	}
	static void invalidate_buffers() { ++epoch; }
	static bool can_capture(uint64_t size)
	{
		return size <= limit.load(std::memory_order_relaxed) &&
			(size >= 6 || ((size == 2 || size == 4) && verifying()));
	}
	static uint64_t capture(uint32_t hash, const void *data, uint64_t size, const std::atomic_uint &frame, Upload::Copy copy = nullptr)
	{
		if (can_capture(size) && hash && data)
			if (auto resources = active())
				return resources->keep(hash, static_cast<const uint8_t *>(data), uint32_t(size), frame, copy);
		return 0;
	}

	bool conflicted(std::initializer_list<uint32_t> hashes)
	{
		if (!ambiguous.load(std::memory_order_acquire))
			return false;
		std::lock_guard lock(mutex);
		for (auto hash : hashes)
			if (conflicts.contains(hash))
				return true;
		return false;
	}
	std::shared_ptr<Analysis> analysis();
	Snapshot resolve(const View &view);
	template<size_t N>
	std::array<Snapshot, N> find(const std::array<Content, N> &inputs)
	{
		std::lock_guard lock(mutex);
		std::array<Snapshot, N> result;
		for (size_t i = 0; i < N; ++i)
			result[i] = block(inputs[i], 0);
		return result;
	}
	Usage usage()
	{
		std::lock_guard lock(mutex);
		return totals;
	}

private:
	static inline std::atomic<uint32_t> limit;
	static inline std::atomic<bool> verify;
	static inline std::atomic<uint32_t> epoch{1};
	static inline std::atomic<std::shared_ptr<Resources>> current;
	std::mutex mutex;
	struct Block {
		Snapshot bytes;
		std::list<uint64_t>::iterator age;
	};
	ResourceRequirements requirements;
	std::shared_ptr<Analysis> cache;
	std::list<uint64_t> ages[2];
	auto &history(uint32_t size) { return ages[requirements.preferred.contains(size)]; }
	std::unordered_map<uint64_t, Block> contents;
	std::atomic<bool> ambiguous{};
	std::unordered_set<uint32_t> conflicts;
	uint32_t retained = 0, frame = 0, copied = 0;
	Usage totals;
	Snapshot block(Content input, uint64_t version);
	uint64_t keep(uint32_t hash, const uint8_t *data, uint32_t size, const std::atomic_uint &frame, Upload::Copy copy);
};
}
