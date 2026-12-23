#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include <map>
#include <span>
#include <vector>

#include "DHashRect.h"

inline DHashRect DHashRect::intersect(DHashRect other) const {
	return {(std::max)(left, other.left), (std::max)(top, other.top),
		(std::min)(right, other.right), (std::min)(bottom, other.bottom)};
}

inline void DHashRect::subtract(DHashRect cut, std::vector<DHashRect> &out) const {
	cut = intersect(cut);
	if (cut.empty()) {
		out.push_back(*this);
		return;
	}
	if (top < cut.top) out.push_back({left, top, right, cut.top});
	if (cut.bottom < bottom) out.push_back({left, cut.bottom, right, bottom});
	if (left < cut.left) out.push_back({left, cut.top, cut.left, cut.bottom});
	if (cut.right < right) out.push_back({cut.right, cut.top, right, cut.bottom});
}

inline bool IsPreferredDHashMip(unsigned mip, unsigned first, unsigned short_side, unsigned preferred)
{
	return mip == first || (std::max)(1u, short_side >> mip) >= preferred;
}

inline int SelectDHashMip(std::span<const uint64_t> written, unsigned width, unsigned height,
	unsigned preferred, uint64_t after, unsigned first, unsigned count)
{
	if (first >= written.size())
		return -1;
	const unsigned end = first + (std::min)(static_cast<unsigned>(written.size()) - first, count);
	int selected = -1;
	for (unsigned i = first; i < end; ++i) {
		unsigned mip = preferred ? end - 1 - (i - first) : i;
		if (preferred && !IsPreferredDHashMip(mip, first, (std::min)(width, height), preferred))
			continue;
		if (written[mip] > after && (selected < 0 || written[mip] > written[selected])) {
			selected = static_cast<int>(mip);
			if (!after) break;
		}
	}
	return selected;
}

struct DHashMipHistory {
	std::array<uint64_t, 16> written{}, invalidated{};
	std::map<unsigned, std::vector<DHashRect>> partial;
	uint64_t generation = 0;

	static DHashRect bounds(unsigned width, unsigned height, unsigned level) {
		return {0, 0, (std::max)(1u, width >> level), (std::max)(1u, height >> level)};
	}

	// A null source area denotes an upload. A copy with no tracked source overwrites
	// its destination with pixels whose initialization is unknown.
	void update(unsigned mip, DHashRect extent, DHashRect dst, uint64_t version,
		const DHashMipHistory *src = nullptr, unsigned src_mip = 0, const DHashRect *src_area = nullptr) {
		if (mip >= written.size() || dst.empty())
			return;
		bool known = !src_area || (src && src_mip < written.size() && src->written[src_mip]);
		uint64_t full_area = extent.area();
		dst = dst.intersect(extent);
		if (dst.empty()) return;
		generation = (std::max)(generation, version);
		if (known && (written[mip] || dst.area() == full_area)) {
			written[mip] = version;
			partial.erase(mip);
			return;
		}

		std::vector<DHashRect> regions;
		if (written[mip])
			extent.subtract(dst, regions);
		else if (auto it = partial.find(mip); it != partial.end())
			for (auto rect : it->second)
				rect.subtract(dst, regions);
		if (known) {
			regions.push_back(dst);
		} else if (src && src_area && src_area->right - src_area->left == dst.right - dst.left
			&& src_area->bottom - src_area->top == dst.bottom - dst.top) {
			auto it = src->partial.find(src_mip);
			if (it != src->partial.end()) {
				for (auto rect : it->second) {
					auto part = rect.intersect(*src_area);
					if (!part.empty())
						regions.push_back({dst.left + (part.left - src_area->left), dst.top + (part.top - src_area->top),
							dst.left + (part.right - src_area->left), dst.top + (part.bottom - src_area->top)});
				}
			}
		}
		uint64_t area = 0;
		for (auto rect : regions)
			area += rect.area();
		if (written[mip] && area != full_area)
			invalidated[mip] = version;
		written[mip] = area == full_area ? version : 0;
		if (area && area != full_area)
			partial[mip] = std::move(regions);
		else
			partial.erase(mip);
	}

	int select(unsigned width, unsigned height, unsigned levels, unsigned preferred, uint64_t after,
		unsigned first = 0, unsigned count = ~0u) const {
		levels = (std::min)(levels, static_cast<unsigned>(written.size()));
		return SelectDHashMip(std::span(written).first(levels), width, height, preferred, after, first, count);
	}
};
