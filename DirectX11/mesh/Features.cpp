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

bool Vertices::positions(Layout layout, Bytes data, Digest &digest, Vertex *output)
{
	Hash coordinates;
	Vertex scratch;
	for (size_t i = 0, n = data.size() / layout.position_stride; i < n; ++i) {
		auto &row = output ? output[i] : scratch;
		memcpy(row.xyz, data.data() + i * layout.position_stride + layout.position_offset, sizeof(row.xyz));
		for (auto &value : row.xyz) {
			const uint32_t magnitude = std::bit_cast<uint32_t>(value) & 0x7fffffffu;
			if (magnitude >= 0x7f800000u)
				return false;
			if (!magnitude)
				value = 0;
		}
		if (!coordinates.append(row.xyz, sizeof(row.xyz)))
			return false;
	}
	return coordinates.finish(digest);
}

bool Vertices::influences(Bytes data, Digest &digest, Vertex *output)
{
	Hash influences;
	Vertex scratch;
	for (size_t i = 0; i < data.size() / 32; ++i) {
		auto &row = output ? output[i] : scratch;
		const auto *weights = data.data() + i * 32;
		for (size_t k = 0; k < 4; ++k) {
			auto &pair = row.influences[k];
			memcpy(&pair.weight, weights + k * 4, 4);
			memcpy(&pair.bone, weights + 16 + k * 4, 4);
			if (!(pair.weight >= 0 && pair.weight <= 1) || pair.bone >= palette_size)
				return false;
		}
		std::sort(row.influences.begin(), row.influences.end(), [](auto a, auto b) {
			return a.bone != b.bone ? a.bone < b.bone : std::strong_order(a.weight, b.weight) < 0;
		});
		double sum = 0;
		for (const auto &pair : row.influences)
			sum += pair.weight;
		if (!valid_weight_sum(sum))
			return false;
		if (!influences.append(row.influences.data(), sizeof(row.influences)))
			return false;
	}
	return influences.finish(digest);
}

static uint32_t index_value(const uint8_t *index, uint32_t width)
{
	uint32_t value = 0;
	memcpy(&value, index, width);
	return value;
}

std::optional<BufferFeatures> fingerprint(BufferLayout layout, Bytes data)
{
	if (!layout.valid() || data.empty() || data.size() > Vertices::workspace_limit || data.size() % layout.stride)
		return {};
	BufferFeatures result{{}, uint32_t(data.size() / layout.stride)};
	auto &digest = result.digest;
	switch (layout.role) {
		case Role::Position:
			if (!Vertices::positions({layout.stride, layout.offset, 0}, data, digest, nullptr))
				return {};
			break;
		case Role::Blend:
			if (!Vertices::influences(data, digest, nullptr))
				return {};
			break;
		case Role::Texcoord:
			if (!hash(data, digest))
				return {};
			break;
		case Role::Index: {
			Hash order;
			for (size_t i = 0; i < data.size(); i += layout.stride) {
				const auto value = index_value(data.data() + i, layout.stride);
				if (!order.append(&value, sizeof(value)))
					return {};
			}
			if (!order.finish(digest))
				return {};
			break;
		}
		default: return {};
	}
	return result;
}

std::optional<Vertices> Vertices::decode(Layout layout, Bytes positions, Bytes uv, Bytes blend)
{
	static_assert(sizeof(Vertex) == 44);
	const size_t count = blend.size() / 32;
	if (!count || blend.size() % 32 || !layout.uv_stride || layout.uv_stride > 256 ||
	    count > workspace_limit / (sizeof(Vertex) + layout.uv_stride) ||
	    layout.position_stride < 12 || layout.position_stride > 256 || layout.position_offset > layout.position_stride - 12 ||
	    positions.size() != count * layout.position_stride || uv.size() != count * layout.uv_stride)
		return {};

	Vertices result;
	result.texcoords.assign(uv.begin(), uv.end());
	result.rows.resize(count);
	auto &f = result.features;
	f.vertices = uint32_t(count);
	f.uv_stride = layout.uv_stride;
	if (!Vertices::positions(layout, positions, f.positions, result.rows.data()) ||
	    !influences(blend, f.influences, result.rows.data()) ||
	    !hash(uv, f.uv) || !hash(blend, f.blend))
		return {};
	return result;
}

std::optional<Surface> Vertices::surface(Bytes indices, uint32_t width, Range range) const
{
	if ((width != 2 && width != 4) || indices.size() % width || !range.count || range.count % 3 ||
	    uint64_t(range.first) + range.count > indices.size() / width)
		return {};
	Hash order, corners;
	const auto *index = indices.data() + size_t(range.first) * width;
	for (uint32_t i = 0; i < range.count; ++i, index += width) {
		const auto value = index_value(index, width);
		const int64_t vertex = int64_t(value) + range.base;
		if (vertex < 0 || uint64_t(vertex) >= rows.size())
			return {};
		const auto &row = rows[size_t(vertex)];
		if (!order.append(&value, sizeof(value)) || !corners.append(&row, sizeof(row)) ||
		    !corners.append(texcoords.data() + size_t(vertex) * features.uv_stride, features.uv_stride))
			return {};
	}
	Surface result;
	result.count = range.count;
	if (!order.finish(result.indices) || !corners.finish(result.corners))
		return {};
	return result;
}
}
