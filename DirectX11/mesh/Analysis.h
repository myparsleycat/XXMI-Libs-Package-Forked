#pragma once

#include "Features.h"
#include "Resources.h"

namespace Mesh {
class Analysis {
	struct Key {
		UploadId upload;
		Role role;
		uint32_t stride, offset;

		Key(const View &view, BufferLayout layout)
			: upload(view.upload()), role(layout.role), stride(layout.stride),
			  offset(role == Role::Position ? layout.offset : 0) {}
		bool operator==(const Key &) const = default;
	};
	struct Hash {
		size_t operator()(const Key &key) const noexcept
		{
			return (key.upload.version * 1099511628211ull) ^ (key.stride << 10) ^ (key.offset << 2) ^ uint32_t(key.role);
		}
	};
	struct Entry {
		Key key;
		std::optional<BufferFeatures> features;
		std::shared_ptr<const uint8_t[]> rows;
		std::optional<Digest> raw_blend;
		size_t size() const
		{
			return rows ? features->count * (key.role == Role::Position ? 12 : key.stride) : 0;
		}
	};
	struct SurfaceKey {
		std::array<UploadId, 4> uploads;
		Layout layout;
		uint32_t width;
		Range range;
		bool operator==(const SurfaceKey &) const = default;
	};
	struct SurfaceHash {
		size_t operator()(const SurfaceKey &key) const noexcept
		{
			uint64_t value = key.width;
			for (const auto &upload : key.uploads)
				value = (value ^ upload.version) * 1099511628211ull;
			for (auto field : {key.layout.position_stride, key.layout.position_offset, key.layout.uv_stride,
				key.range.first, key.range.count, uint32_t(key.range.base)})
				value = (value ^ field) * 1099511628211ull;
			return value ^ (value >> 32);
		}
	};
	struct CachedSurface {
		Streams streams;
		std::optional<Surface> surface;
	};

	std::mutex mutex;
	std::list<Entry> with_rows, digest_only;
	auto &history(const Entry &entry) { return entry.rows ? with_rows : digest_only; }
	std::unordered_map<Key, std::list<Entry>::iterator, Hash> lookup;
	size_t retained = 0;
	std::unordered_map<SurfaceKey, CachedSurface, SurfaceHash> surfaces;
	// Pointers into an unordered_map survive rehash. Each key stays in the ring until its own eviction.
	std::array<const SurfaceKey *, 256> surface_keys{};
	size_t next_surface = 0;

	Entry *find(Key key);
	Entry &save(Entry entry);
	Entry &decode(const View &view, BufferLayout layout, const Upload &upload,
		bool keep_rows, const BufferFeatures *known = nullptr);

public:
	struct BufferResult {
		std::optional<BufferFeatures> features;
		bool reused;
	};
	struct Result {
		Streams streams;
		std::optional<Surface> surface;
		size_t decoded_bytes;
	};
	BufferResult buffer(const View &view, BufferLayout layout, const Snapshot &bytes, bool keep_rows);
	std::optional<Vertices> vertices(Resources &resources, const std::array<View, 4> &views, Layout layout);
	std::optional<Result> mesh(Resources &resources, const std::array<View, 4> &views,
		Layout layout, uint32_t width, Range range);
};
}
