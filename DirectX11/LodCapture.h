#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace LodMapping { struct Batch; }
class CaptureReadback;

namespace LodCapture {
struct Stream {
	uint64_t serial, offset;
	unsigned slot, stride;
	uint32_t upload_hash;
	auto operator<=>(const Stream &) const = default;
};

struct IndexRange {
	uint32_t hash = 0;
	unsigned low = UINT32_MAX, high = 0;
	void append(std::span<const uint8_t> bytes, unsigned width);
	auto operator<=>(const IndexRange &) const = default;
};

struct VertexWeights {
	unsigned vertex;
	std::array<uint8_t, 4> bones;
	std::array<uint16_t, 4> weights;
	auto operator<=>(const VertexWeights &) const = default;
};

struct BlendSample {
	unsigned slot = UINT32_MAX;
	std::vector<VertexWeights> vertices;
	auto operator<=>(const BlendSample &) const = default;
};

struct Draw {
	uint64_t vs, ps, ib, offset;
	unsigned width, count, first, instances, first_instance;
	int base_vertex;
	uint32_t index_hash;
	uint32_t index_upload_hash;
	uint64_t index_upload_bytes;
	std::vector<Stream> streams;
	bool processed, skipped, mod_draw;
	std::shared_ptr<struct IndexProbe> probe;
	IndexRange range{};
	uint64_t pipeline;
	unsigned per_instance;
	BlendSample blend;
};

struct ProbeKey {
	uint64_t serial, offset;
	unsigned width, bytes;
	uint32_t hash, upload_hash;
	auto operator<=>(const ProbeKey &) const = default;
};

struct IndexProbe {
	ProbeKey key;
	std::shared_ptr<CaptureReadback> readback;
	unsigned submitted;
};

struct Skin {
	uint64_t shader;
	unsigned count;
	Stream source, weights, output;
};

// A recording can be discarded, submitted again, or executed by a primary list.
struct Recording {
	uint64_t session;
	unsigned batch;
	std::shared_ptr<LodMapping::Batch> automatic;
};

inline std::atomic<uint64_t> active{};
void configure();
void present();
bool reserve_mapped_bytes(unsigned bytes);
void record(Recording &list, uint64_t session, Draw draw);
void record(Recording &list, uint64_t session, const Skin &skin);
void processed(const Recording &list, bool skipped, bool mod_draw);
void execute(Recording &parent, const Recording &child);
void submit(const Recording &list, bool vulkan, const void *queue);
}
