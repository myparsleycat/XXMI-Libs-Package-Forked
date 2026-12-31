#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Mesh {
using Bytes = std::span<const uint8_t>;
using Digest = std::array<uint8_t, 32>;

enum class Role : uint32_t { Position, Texcoord, Blend, Index, Unknown };

struct BufferLayout {
	Role role;
	uint32_t stride, offset = 0, format = 0;
	auto operator<=>(const BufferLayout &) const = default;
	bool valid() const;
};

struct BufferFeatures {
	Digest digest;
	uint32_t count;
	auto operator<=>(const BufferFeatures &) const = default;
};

std::optional<BufferFeatures> fingerprint(BufferLayout layout, Bytes data);

struct BufferToken {
	uint32_t slot;
	BufferLayout layout;
	BufferFeatures features;
	auto operator<=>(const BufferToken &) const = default;
	bool skin_input() const
	{
		return (slot == 0 && layout.role == Role::Position) || (slot == 2 && layout.role == Role::Blend);
	}
	std::string text() const;
	static std::optional<BufferToken> parse(std::string_view value);
};

struct Layout {
	uint32_t position_stride, position_offset, uv_stride;
	bool operator==(const Layout &) const = default;
};

struct Range {
	uint32_t first, count;
	int32_t base;
	bool covers(uint32_t bytes, uint32_t width) const { return !first && uint64_t(count) * width == bytes; }
	bool operator==(const Range &) const = default;
};

struct Streams {
	Digest positions, uv, blend, influences;
	uint32_t vertices, uv_stride;
	bool operator==(const Streams &) const = default;
};

struct Surface {
	Digest indices, corners;
	uint32_t count;
	bool operator==(const Surface &) const = default;
};

class Vertices {
	friend class Analysis;
	friend std::optional<BufferFeatures> fingerprint(BufferLayout, Bytes);
	std::array<std::shared_ptr<const uint8_t[]>, 3> data;
	Streams features;
	size_t decoded_bytes = 0;

	Vertices() = default;
	static std::optional<BufferFeatures> analyze(BufferLayout layout, Bytes data, uint8_t *rows,
		bool validated, const BufferFeatures *known);
	static std::optional<Digest> raw_digest(Bytes data);
	static bool supported(Layout layout, size_t positions, size_t uv, size_t blend);
	std::optional<Digest> corners(Bytes indices, uint32_t width, Range range) const;

public:
	static constexpr size_t workspace_limit = 16u << 20;
	const Streams &streams() const { return features; }
	size_t bytes() const { return size_t(features.vertices) * (44 + features.uv_stride); }
	std::optional<Surface> surface(Bytes indices, uint32_t width, Range range, const Digest *known_order = nullptr) const;
};
}
