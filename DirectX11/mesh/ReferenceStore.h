#pragma once

#include "Features.h"
#include "Program.h"
#include "../lod/Observation.h"
#include <string>

namespace Mesh {
struct Format {
	LodBackend backend;
	LodSlots slots;
	uint8_t indices_declared;
	uint32_t uv_format;
	Layout layout;
	uint64_t producer;
	bool compute() const { return backend == LodBackend::Dx12 && producer; }
	bool operator==(const Format &) const = default;
};

struct BindingSet {
	std::array<uint32_t, 3> hashes;
	uint32_t mask;
	bool operator==(const BindingSet &) const = default;
};

struct Reference {
	uint64_t build;
	uint32_t hash;
	Role role;
	Format format;
	Range range;
	Streams streams;
	Surface surface;
	BindingSet bindings;
	bool operator==(const Reference &) const = default;
};

struct BufferReference {
	uint64_t build, producer;
	uint32_t hash;
	LodBackend backend;
	BufferLayout layout;
	BufferFeatures features;
	uint32_t slot;
	static std::optional<BufferReference> from_mesh(const Reference &reference, Role role);
	bool operator==(const BufferReference &) const = default;
};

template<class Record>
class Store {
	struct Bucket {
		std::vector<Record> records;
		bool incomplete = false;
	};
	std::array<Bucket, 256> buckets;
	std::wstring directory;
	std::array<uint64_t, 3> scope{};
	uint64_t build = 0;
	bool load(uint32_t shard, Bucket &bucket);

public:
	explicit Store(const wchar_t *path) : directory(path) {}
	void open(const Program &program);
	bool learn(Record record);
	const auto &records(uint32_t hash) const { return buckets[hash >> 24].records; }
	bool incomplete(uint32_t hash) const { return buckets[hash >> 24].incomplete; }
};

using ReferenceStore = Store<Reference>;
using BufferStore = Store<BufferReference>;
}
