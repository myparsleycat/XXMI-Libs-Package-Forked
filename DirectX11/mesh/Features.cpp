#include "Features.h"
#include "Weights.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <compare>
#include <format>
#include <ranges>
#include <cstring>
#include <windows.h>
#include <bcrypt.h>
#include "../../DxgiFormatSize.h"

#pragma comment(lib, "bcrypt.lib")

namespace Mesh {
namespace {
class Hash {
	BCRYPT_HASH_HANDLE handle = nullptr;
	std::array<uint8_t, 8192> block;
	size_t used = 0;

	bool flush()
	{
		if (!handle || !BCRYPT_SUCCESS(BCryptHashData(handle, block.data(), ULONG(used), 0)))
			return false;
		used = 0;
		return true;
	}

public:
	Hash()
	{
		if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &handle, nullptr, 0, nullptr, 0, 0)))
			handle = nullptr;
	}
	Hash(const Hash &) = delete;
	Hash &operator=(const Hash &) = delete;
	~Hash()
	{
		if (handle)
			BCryptDestroyHash(handle);
	}

	bool append(const void *data, size_t size)
	{
		if (size > block.size() || (size > block.size() - used && !flush()))
			return false;
		memcpy(block.data() + used, data, size);
		used += size;
		return true;
	}

	bool corner(const uint8_t *position, const uint8_t *weights, const uint8_t *uv, uint32_t stride)
	{
		const auto size = 44 + stride;
		if (size > block.size() - used && !flush())
			return false;
		auto out = block.data() + used;
		memcpy(out, position, 12);
		memcpy(out + 12, weights, 32);
		memcpy(out + 44, uv, stride);
		used += size;
		return true;
	}

	bool finish(Digest &digest)
	{
		return flush() && BCRYPT_SUCCESS(BCryptFinishHash(handle, digest.data(), ULONG(digest.size()), 0));
	}
};

bool hash(Bytes data, Digest &digest)
{
	return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()),
		ULONG(data.size()), digest.data(), ULONG(digest.size())));
}
}

bool BufferLayout::valid() const
{
	if (!stride || stride > 256)
		return false;
	switch (role) {
		case Role::Position: return stride >= 12 && offset <= stride - 12 && !format;
		case Role::Texcoord:
			return (format == DXGI_FORMAT_R32G32B32A32_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT ||
				format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R8G8B8A8_UINT) &&
				offset < stride && dxgi_format_size(DXGI_FORMAT(format)) <= stride - offset;
		case Role::Blend: return stride == 32 && !offset && !format;
		case Role::Index: return (stride == 2 || stride == 4) && !offset && !format;
		default: return false;
	}
}

static constexpr std::string_view roles[]{"position", "texcoord", "blend", "ib"};

std::string BufferToken::text() const
{
	if (!layout.valid())
		return {};
	auto value = std::format("bf1:{}:{}:{}:{}:{}:{}:", roles[size_t(layout.role)],
		slot == UINT32_MAX ? "ib" : std::to_string(slot), layout.stride, layout.offset, layout.format, features.count);
	for (auto byte : features.digest)
		std::format_to(std::back_inserter(value), "{:02x}", byte);
	return value;
}

std::optional<BufferToken> BufferToken::parse(std::string_view value)
{
	std::array<std::string_view, 8> fields;
	size_t n = 0;
	for (auto field : value | std::views::split(':')) {
		if (n == fields.size() || field.empty())
			return {};
		fields[n++] = {field.data(), field.size()};
	}
	if (n != fields.size() || fields[0] != "bf1" || fields[7].size() != 64)
		return {};
	auto role = std::ranges::find(roles, fields[1]);
	if (role == std::end(roles))
		return {};
	BufferToken token{UINT32_MAX, {Role(role - roles)}, {}};
	const auto number = [](std::string_view field, auto &out, int base = 10) {
		const auto end = field.data() + field.size();
		const auto result = std::from_chars(field.data(), end, out, base);
		return result.ec == std::errc{} && result.ptr == end;
	};
	auto &layout = token.layout;
	if (layout.role == Role::Index ? fields[2] != "ib" : !number(fields[2], token.slot) || token.slot >= 32)
		return {};
	if (!number(fields[3], layout.stride) || !number(fields[4], layout.offset) || !number(fields[5], layout.format) ||
	    !layout.valid() || !number(fields[6], token.features.count) || !token.features.count ||
	    token.features.count > Vertices::workspace_limit / layout.stride)
		return {};
	for (size_t i = 0; i < token.features.digest.size(); ++i)
		if (!number(fields[7].substr(2 * i, 2), token.features.digest[i], 16))
			return {};
	return token;
}

namespace {
struct Influence {
	uint32_t bone;
	float weight;
};

template<class Row, class Decode>
bool canonical(Bytes data, size_t stride, Digest *digest, uint8_t *output, Decode decode)
{
	const auto count = data.size() / stride;
	if (output) {
		for (size_t i = 0; i < count; ++i) {
			Row row;
			if (!decode(data.data() + i * stride, row))
				return false;
			memcpy(output + i * sizeof(Row), &row, sizeof(row));
		}
		return !digest || hash({output, count * sizeof(Row)}, *digest);
	}
	Hash stream;
	for (size_t i = 0; i < count; ++i) {
		Row row;
		if (!decode(data.data() + i * stride, row) || !stream.append(&row, sizeof(row)))
			return false;
	}
	return stream.finish(*digest);
}

bool positions(BufferLayout layout, Bytes data, Digest *digest, uint8_t *output)
{
	return canonical<std::array<uint32_t, 3>>(data, layout.stride, digest, output,
		[&](const uint8_t *source, auto &row) {
			memcpy(row.data(), source + layout.offset, sizeof(row));
			for (auto &bits : row) {
				const auto magnitude = bits & 0x7fffffffu;
				if (magnitude >= 0x7f800000u)
					return false;
				if (!magnitude)
					bits = 0;
			}
			return true;
		});
}

bool influences(Bytes data, Digest *digest, uint8_t *output, bool validated)
{
	static_assert(sizeof(Influence) == 8);
	return canonical<std::array<Influence, 4>>(data, sizeof(VertexWeights), digest, output,
		[validated](const uint8_t *source, auto &row) {
			const auto weights = VertexWeights::read(source);
			if (!validated && !weights.valid())
				return false;
			for (unsigned i = 0; i < 4; ++i)
				row[i] = {weights.indices[i], weights.weights[i]};
			// A four-input sorting network preserves the signed-zero tie break.
			const auto sort_pair = [&](size_t i, size_t j) {
				auto &a = row[i];
				auto &b = row[j];
				if (a.bone != b.bone ? a.bone > b.bone : std::strong_order(a.weight, b.weight) > 0)
					std::swap(a, b);
			};
			sort_pair(0, 1);
			sort_pair(2, 3);
			sort_pair(0, 2);
			sort_pair(1, 3);
			sort_pair(1, 2);
			return true;
		});
}

bool order(Bytes data, uint32_t width, Digest &digest)
{
	if (width == 4)
		return hash(data, digest);
	Hash stream;
	for (size_t i = 0; i < data.size(); i += 2) {
		uint32_t value = 0;
		memcpy(&value, data.data() + i, 2);
		if (!stream.append(&value, sizeof(value)))
			return false;
	}
	return stream.finish(digest);
}
}

std::optional<BufferFeatures> fingerprint(BufferLayout layout, Bytes data)
{
	if (!layout.valid() || data.empty() || data.size() > Vertices::workspace_limit || data.size() % layout.stride)
		return {};
	return Vertices::analyze(layout, data, nullptr, false, nullptr);
}

std::optional<Digest> Vertices::raw_digest(Bytes data)
{
	Digest digest;
	if (!hash(data, digest))
		return {};
	return digest;
}

std::optional<BufferFeatures> Vertices::analyze(BufferLayout layout, Bytes data, uint8_t *rows,
	bool validated, const BufferFeatures *known)
{
	BufferFeatures result{{}, uint32_t(data.size() / layout.stride)};
	auto *digest = known ? nullptr : &result.digest;
	switch (layout.role) {
		case Role::Position:
			if (!positions(layout, data, digest, rows))
				return {};
			break;
		case Role::Blend:
			if (!influences(data, digest, rows, validated))
				return {};
			break;
		case Role::Texcoord:
			if (digest && !hash(data, *digest))
				return {};
			break;
		case Role::Index:
			if (!order(data, layout.stride, result.digest))
				return {};
			break;
		default: return {};
	}
	return known ? *known : result;
}

bool Vertices::supported(Layout layout, size_t positions, size_t uv, size_t blend)
{
	const size_t count = blend / sizeof(VertexWeights);
	return count && !(blend % sizeof(VertexWeights)) && layout.uv_stride && layout.uv_stride <= 256 &&
		count <= workspace_limit / (44 + layout.uv_stride) &&
		BufferLayout{Role::Position, layout.position_stride, layout.position_offset}.valid() &&
		positions == count * layout.position_stride && uv == count * layout.uv_stride;
}

std::optional<Digest> Vertices::corners(Bytes indices, uint32_t width, Range range) const
{
	if ((width != 2 && width != 4) || indices.size() % width || !range.count || range.count % 3 ||
	    uint64_t(range.first) + range.count > indices.size() / width)
		return {};
	Hash hash;
	const auto *index = indices.data() + size_t(range.first) * width;
	const auto *positions = data[0].get(), *uv = data[1].get(), *blend = data[2].get();
	for (uint32_t i = 0; i < range.count; ++i, index += width) {
		uint32_t value = 0;
		memcpy(&value, index, width);
		const int64_t vertex = int64_t(value) + range.base;
		if (vertex < 0 || uint64_t(vertex) >= features.vertices ||
		    !hash.corner(positions + vertex * 12, blend + vertex * 32, uv + vertex * features.uv_stride, features.uv_stride))
			return {};
	}
	Digest digest;
	if (!hash.finish(digest))
		return {};
	return digest;
}

std::optional<Surface> Vertices::surface(Bytes indices, uint32_t width, Range range, const Digest *known_order) const
{
	const auto digest = corners(indices, width, range);
	if (!digest)
		return {};
	Surface result{{}, *digest, range.count};
	if (known_order)
		result.indices = *known_order;
	else if (!order(indices.subspan(size_t(range.first) * width, size_t(range.count) * width), width, result.indices))
		return {};
	return result;
}
}
