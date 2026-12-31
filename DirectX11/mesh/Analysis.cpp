#include "Analysis.h"
#include <iterator>

namespace Mesh {
Analysis::Entry *Analysis::find(Key key)
{
	auto it = lookup.find(key);
	if (it == lookup.end())
		return nullptr;
	auto &entries = history(*it->second);
	entries.splice(entries.begin(), entries, it->second);
	return &entries.front();
}

Analysis::Entry &Analysis::save(Entry entry)
{
	auto &entries = history(entry);
	auto [position, inserted] = lookup.try_emplace(entry.key);
	auto &it = position->second;
	if (inserted) {
		it = entries.insert(entries.begin(), std::move(entry));
	} else {
		retained -= it->size();
		entry.raw_blend = it->raw_blend;
		entries.splice(entries.begin(), history(*it), it);
		*it = std::move(entry);
	}
	retained += it->size();
	// Budget three streams per mesh, keeping small digests after their rows age out.
	while (with_rows.size() > 128 * 3 || retained > Vertices::workspace_limit) {
		auto oldest = std::prev(with_rows.end());
		retained -= oldest->size();
		oldest->rows.reset();
		digest_only.splice(digest_only.begin(), with_rows, oldest);
	}
	if (lookup.size() > 8192) {
		lookup.erase(digest_only.back().key);
		digest_only.pop_back();
	}
	return *it;
}

Analysis::Entry &Analysis::decode(const View &view, BufferLayout layout, const Upload &upload,
	bool keep_rows, const BufferFeatures *known)
{
	const bool blend = layout.role == Role::Blend;
	std::shared_ptr<uint8_t[]> rows;
	if (keep_rows && layout.role != Role::Index) {
		if (layout.role == Role::Texcoord)
			rows = upload.bytes;
		else {
			const auto size = blend ? view.bytes : view.bytes / layout.stride * 12;
			rows = std::make_shared_for_overwrite<uint8_t[]>(size);
		}
	}
	auto features = Vertices::analyze(layout, upload, rows.get(),
		blend && upload.valid_weights.load(std::memory_order_relaxed), known);
	if (blend && features)
		upload.valid_weights.store(true, std::memory_order_relaxed);
	if (!features)
		rows.reset();
	return save({{view, layout}, features, std::move(rows)});
}

Analysis::BufferResult Analysis::buffer(const View &view, BufferLayout layout, const Snapshot &bytes, bool keep_rows)
{
	if (view.version <= 1 || !layout.valid() || !view.bytes || view.bytes > Vertices::workspace_limit ||
	    view.bytes % layout.stride)
		return {};
	std::lock_guard lock(mutex);
	const Key key{view, layout};
	if (auto *entry = find(key))
		return {entry->features, true};
	if (!bytes || bytes->id != view.upload())
		return {};
	return {decode(view, layout, *bytes, keep_rows).features, false};
}

std::optional<Vertices> Analysis::vertices(Resources &resources, const std::array<View, 4> &views, Layout layout)
{
	if (!Vertices::supported(layout, views[0].bytes, views[1].bytes, views[2].bytes))
		return {};
	const BufferLayout layouts[]{
		{Role::Position, layout.position_stride, layout.position_offset},
		{Role::Texcoord, layout.uv_stride},
		{Role::Blend, 32}
	};
	Vertices result;
	auto &features = result.features;
	features.vertices = views[2].bytes / sizeof(VertexWeights);
	features.uv_stride = layout.uv_stride;
	Digest *digests[]{&features.positions, &features.uv, &features.influences};
	std::lock_guard lock(mutex);
	for (size_t i = 0; i < result.data.size(); ++i) {
		const auto &view = views[i];
		const auto format = layouts[i];
		auto *entry = find({view, format});
		if (entry && !entry->features)
			return {};
		const bool blend = format.role == Role::Blend;
		if (!entry || !entry->rows || (blend && !entry->raw_blend)) {
			auto bytes = resources.resolve(view);
			if (!bytes)
				return {};
			if (!entry || !entry->rows) {
				entry = &decode(view, format, *bytes, true, entry ? &*entry->features : nullptr);
				if (!entry->features)
					return {};
				result.decoded_bytes += entry->size();
			}
			if (blend && !entry->raw_blend) {
				entry->raw_blend = Vertices::raw_digest(*bytes);
				if (!entry->raw_blend)
					return {};
			}
		}
		if (blend)
			features.blend = *entry->raw_blend;
		result.data[i] = entry->rows;
		*digests[i] = entry->features->digest;
	}
	return result;
}

std::optional<Analysis::Result> Analysis::mesh(Resources &resources, const std::array<View, 4> &views,
	Layout layout, uint32_t width, Range range)
{
	SurfaceKey key{{}, layout, width, range};
	for (size_t i = 0; i < views.size(); ++i) {
		if (views[i].version <= 1)
			return {};
		key.uploads[i] = views[i].upload();
	}
	{
		std::lock_guard lock(mutex);
		if (auto it = surfaces.find(key); it != surfaces.end())
			return Result{it->second.streams, it->second.surface};
	}
	const auto &ib = views[3];
	auto bytes = resources.resolve(ib);
	if (!bytes)
		return {};
	auto points = vertices(resources, views, layout);
	if (!points)
		return {};
	const bool whole = range.covers(ib.bytes, width);
	const Key index{ib, {Role::Index, width}};
	std::lock_guard lock(mutex);
	auto [it, added] = surfaces.try_emplace(key);
	auto &cached = it->second;
	if (!added)
		return Result{cached.streams, cached.surface};
	auto &oldest = surface_keys[next_surface++ % surface_keys.size()];
	if (oldest)
		surfaces.erase(*oldest);
	oldest = &it->first;
	const auto *entry = whole ? find(index) : nullptr;
	const auto *known = entry && entry->features ? &entry->features->digest : nullptr;
	auto surface = points->surface(*bytes, width, range, known);
	if (surface && whole && !known)
		save({index, BufferFeatures{surface->indices, surface->count}});
	cached = {points->streams(), surface};
	return Result{cached.streams, surface, points->decoded_bytes};
}
}
