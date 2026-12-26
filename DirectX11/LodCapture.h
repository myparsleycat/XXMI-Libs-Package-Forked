#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace LodCapture {
struct Stream {
	uint64_t serial, offset;
	unsigned slot, stride;
	uint32_t upload_hash;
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
};

inline std::atomic<uint64_t> active{};
void configure();
void present();
bool reserve_mapped_bytes(unsigned bytes);
void record(Recording &list, uint64_t session, Draw draw);
void record(Recording &list, uint64_t session, const Skin &skin);
void processed(Recording list, bool skipped, bool mod_draw);
void execute(Recording &parent, Recording child);
void submit(Recording list, bool vulkan, const void *queue);
}
