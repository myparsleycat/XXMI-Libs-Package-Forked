#pragma once

#include "ReferenceStore.h"
#include <atomic>
#include <cstring>

namespace Mesh {
class BufferIndex {
	struct Key {
		uint64_t producer;
		LodBackend backend;
		BufferLayout layout;
		BufferFeatures features;
		uint32_t slot;
		bool operator==(const Key &) const = default;

		explicit Key(const BufferReference &r)
			: producer(r.producer), backend(r.backend), layout(r.layout), features(r.features), slot(r.slot)
		{
			if (layout.role == Role::Index)
				layout.stride = 0;
		}
	};
	struct Hash {
		size_t operator()(const Key &key) const
		{
			size_t value;
			std::memcpy(&value, key.features.digest.data(), sizeof(value));
			return value;
		}
	};
	struct Match {
		uint32_t hash = 0;
		bool ambiguous = false;
		std::vector<std::atomic<uint64_t> *> results;
	};
	std::unordered_map<Key, Match, Hash> matches;
	uint64_t incomplete = 0;
	static uint64_t bit(uint32_t slot) { return 1ull << (slot == UINT32_MAX ? 32 : slot); }

public:
	void invalidate(uint32_t slot)
	{
		if (incomplete & bit(slot))
			return;
		incomplete |= bit(slot);
		for (auto &[key, match] : matches)
			if (key.slot == slot)
				for (auto *result : match.results)
					result->store(0, std::memory_order_release);
	}

	void add(const BufferReference &record, uint32_t ready)
	{
		if (incomplete & bit(record.slot))
			return;
		auto &match = matches[Key(record)];
		if (match.ambiguous || match.hash == record.hash)
			return;
		match.ambiguous = match.hash != 0;
		match.hash = record.hash;
		for (auto *result : match.results)
			result->store(match.ambiguous ? 0 : (uint64_t(ready) << 32) | record.hash, std::memory_order_release);
	}

	void resolve(const BufferReference &record, uint32_t ready, std::atomic<uint64_t> &result)
	{
		if (incomplete & bit(record.slot))
			return;
		auto &match = matches[Key(record)];
		if (match.ambiguous)
			return;
		match.results.push_back(&result);
		if (match.hash)
			result.store((uint64_t(ready) << 32) | match.hash, std::memory_order_release);
	}
};
}
