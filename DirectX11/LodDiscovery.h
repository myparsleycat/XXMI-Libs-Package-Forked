#pragma once

#include "LodCapture.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>

namespace LodMapping {
struct Part {
	uint32_t hash;
	unsigned width, count, first;
	int base;
	uint64_t offset, upload_bytes;
	auto operator<=>(const Part &) const = default;
};

struct Context {
	uint64_t vs, ps;
	unsigned instances, first_instance;
	std::vector<LodCapture::Stream> streams;
	std::vector<LodCapture::Stream> skin;
	uint64_t pipeline;
	unsigned per_instance;
	auto operator<=>(const Context &) const = default;
};

using Parts = std::vector<Part>;
using Rules = std::vector<unsigned>;
using Sources = std::vector<std::pair<Part, Rules>>;

inline bool contains(const Sources &sources, const Part &part)
{
	return std::ranges::find(sources, part, &Sources::value_type::first) != sources.end();
}

struct Observation {
	const void *queue = nullptr;
	Sources replaced;
	Parts native;
	bool conflict = false;
	bool vulkan = false;
	bool inactive = false;
	std::map<Part, LodCapture::IndexRange> ranges;
	std::map<Part, LodCapture::BlendSample> blends;
};

struct Track {
	const void *queue = nullptr;
	bool vulkan = false;
	unsigned last_frame = 0;
	Sources source;
	std::vector<Parts> path;
	size_t level = 0;
	std::map<Part, LodCapture::IndexRange> ranges;
	std::map<Part, LodCapture::BlendSample> blends;
	enum class Phase { Empty, Near, Far, Returned, Conflict } phase = Phase::Empty;

	bool observe(unsigned frame, Observation &sample, bool known)
	{
		last_frame = frame;
		auto &near_parts = sample.replaced;
		auto &far_parts = sample.native;
		if (sample.conflict || (!near_parts.empty() && !far_parts.empty()) ||
				std::ranges::adjacent_find(far_parts) != far_parts.end()) {
			phase = Phase::Conflict;
			return false;
		}
		if (phase == Phase::Conflict)
			return false;
		for (auto &[part, weights] : sample.blends) {
			auto [entry, inserted] = blends.try_emplace(part, std::move(weights));
			if (!inserted && entry->second != weights) {
				phase = Phase::Conflict;
				return false;
			}
		}
		const auto previous = ranges.size();
		for (auto &[part, range] : sample.ranges) {
			auto [entry, inserted] = ranges.emplace(part, range);
			if (!inserted && entry->second != range) {
				phase = Phase::Conflict;
				return false;
			}
		}
		const bool recheck = phase == Phase::Returned && ranges.size() != previous;
		if (!near_parts.empty()) {
			if (!source.empty() && source != near_parts) {
				phase = Phase::Conflict;
				return false;
			}
			source = std::move(near_parts);
			if (phase == Phase::Far) {
				if (level != 1) {
					phase = Phase::Conflict;
					return false;
				}
				level = 0;
				phase = Phase::Returned;
				return true;
			}
			level = 0;
			if (phase == Phase::Empty)
				phase = Phase::Near;
		} else if (!far_parts.empty() && !source.empty()) {
			if (std::ranges::any_of(far_parts, [&](const Part &p) { return contains(source, p); })) {
				phase = Phase::Conflict;
				return false;
			}
			if (level && path[level - 1] == far_parts)
				return recheck;
			auto existing = std::ranges::find(path, far_parts);
			if (existing != path.end()) {
				size_t next = existing - path.begin() + 1;
				if (phase != Phase::Returned && next + 1 != level) {
					phase = Phase::Conflict;
					return false;
				}
				level = next;
				return recheck;
			}
			if (level != path.size() || path.size() == 8) {
				phase = Phase::Conflict;
				return false;
			}
			path.push_back(std::move(far_parts));
			level = path.size();
			phase = known ? Phase::Returned : Phase::Far;
			return known;
		}
		return recheck;
	}

	bool has_ranges(const Parts &targets) const
	{
		auto known = [&](const Part &part) { return ranges.contains(part); };
		return std::ranges::all_of(source, known, &Sources::value_type::first) && std::ranges::all_of(targets, known);
	}

	bool intersects(const Part &a, const Part &b) const
	{
		const auto &first = ranges.at(a), &second = ranges.at(b);
		return int64_t(first.low) + a.base <= int64_t(second.high) + b.base &&
			int64_t(second.low) + b.base <= int64_t(first.high) + a.base;
	}
};

using Partition = std::map<Part, Rules>;

inline std::optional<Partition> partition(const Sources &source, const Parts &target,
		const std::map<unsigned, Part> &assignments)
{
	Partition result;
	std::set<unsigned> used;
	for (const auto &[part, rules] : source) {
		if (rules.empty())
			return {};
		for (auto id : rules) {
			if (!used.insert(id).second)
				return {};
			auto it = assignments.find(id);
			if (it == assignments.end() && target.size() != 1)
				return {};
			const Part &to = it == assignments.end() ? target.front() : it->second;
			if (std::ranges::find(target, to) == target.end())
				return {};
			result[to].push_back(id);
		}
	}
	if (result.empty() || result.size() != target.size())
		return {};
	return result;
}

struct Palette {
	std::vector<uint32_t> rows;
	std::vector<std::vector<uint64_t>> poses;
};

struct MixedBlend {
	uint8_t groups[4];
	uint16_t weights[4];
};

inline std::optional<Palette> infer_rows(const LodCapture::BlendSample &source, const LodCapture::BlendSample &target)
{
	if (source.slot != target.slot)
		return {};
	Palette rows;
	rows.rows.resize(256, UINT32_MAX);
	std::array<unsigned, 256> votes{};
	using LodCapture::VertexWeights;
	std::vector<std::pair<const VertexWeights *, const VertexWeights *>> ambiguous;
	auto other = target.vertices.begin();
	for (const auto &vertex : source.vertices) {
		while (other != target.vertices.end() && other->vertex < vertex.vertex)
			++other;
		if (other == target.vertices.end())
			break;
		if (other->vertex != vertex.vertex)
			continue;
		if (!std::ranges::is_permutation(vertex.weights, other->weights))
			return {};
		for (unsigned i = 0; i < vertex.weights.size(); ++i) {
			auto weight = vertex.weights[i];
			if (!weight)
				continue;
			if (std::ranges::count(vertex.weights, weight) != 1) {
				if (ambiguous.empty() || ambiguous.back().first != &vertex)
					ambiguous.emplace_back(&vertex, &*other);
				continue;
			}
			auto from = vertex.bones[i];
			auto to = other->bones[std::ranges::find(other->weights, weight) - other->weights.begin()];
			if (votes[from] && rows.rows[from] != to)
				return {};
			rows.rows[from] = to;
			++votes[from];
		}
	}
	// Equal weights cannot cast votes, but must admit the rows inferred from other vertices.
	for (auto [from, to] : ambiguous) {
		auto available = to->weights;
		for (unsigned i = 0; i < from->weights.size(); ++i) {
			auto weight = from->weights[i];
			auto row = rows.rows[from->bones[i]];
			if (!weight || row == UINT32_MAX)
				continue;
			unsigned j = 0;
			while (j < available.size() && (available[j] != weight || to->bones[j] != row))
				++j;
			if (j == available.size())
				return {};
			available[j] = 0;
		}
	}
	for (unsigned i = 0; i < votes.size(); ++i)
		if (votes[i] < 2)
			rows.rows[i] = UINT32_MAX;
	return rows;
}

inline std::optional<std::vector<uint16_t>> reconstruct(const Palette &source, const Palette &target,
		const std::set<unsigned> &required)
{
	if (required.empty() || source.rows.size() > 65536 || target.rows.size() > 65536 ||
			source.poses.size() != target.poses.size())
		return {};
	std::map<uint32_t, std::vector<uint16_t>> by_row;
	for (size_t i = 0; i < target.rows.size(); ++i)
		by_row[target.rows[i]].push_back(static_cast<uint16_t>(i));
	std::vector<uint16_t> result(source.rows.size());
	for (unsigned index : required) {
		if (index >= result.size() || source.rows[index] == UINT32_MAX)
			return {};
		auto &options = by_row[source.rows[index]];
		std::optional<uint16_t> match;
		for (auto candidate : options) {
			bool consistent = true;
			for (size_t pose = 0; pose < source.poses.size(); ++pose) {
				if (source.poses[pose].size() != source.rows.size() || target.poses[pose].size() != target.rows.size())
					return {};
				if (source.poses[pose][index] != target.poses[pose][candidate]) {
					consistent = false;
					break;
				}
			}
			if (!consistent)
				continue;
			if (match)
				return {};
			match = candidate;
		}
		if (!match)
			return {};
		result[index] = *match;
	}
	return result;
}

template<class Blend>
bool remap_blend(std::span<uint8_t> data, std::span<const uint32_t> vertices,
		const Palette &source, const Palette &target)
{
	if (data.size() % sizeof(Blend))
		return false;
	Blend blend;
	using Index = std::remove_reference_t<decltype(blend.groups[0])>;
	using Weight = std::remove_reference_t<decltype(blend.weights[0])>;
	std::set<unsigned> required;
	for (auto vertex : vertices) {
		if (vertex >= data.size() / sizeof(Blend))
			return false;
		memcpy(&blend, data.data() + vertex * sizeof(Blend), sizeof(Blend));
		unsigned sum = 0;
		for (size_t j = 0; j < std::size(blend.weights); ++j) {
			if (blend.weights[j])
				required.insert(blend.groups[j]);
			sum += blend.weights[j];
		}
		if (sum && sum != (std::numeric_limits<Weight>::max)())
			return false;
	}
	auto mapping = reconstruct(source, target, required);
	if (!mapping || std::ranges::any_of(*mapping, [](unsigned id) { return id > (std::numeric_limits<Index>::max)(); }))
		return false;
	for (auto vertex : vertices) {
		auto ptr = data.data() + vertex * sizeof(Blend);
		memcpy(&blend, ptr, sizeof(Blend));
		for (size_t j = 0; j < std::size(blend.weights); ++j)
			blend.groups[j] = blend.weights[j] ? Index((*mapping)[blend.groups[j]]) : 0;
		memcpy(ptr, &blend, sizeof(Blend));
	}
	return true;
}
}
