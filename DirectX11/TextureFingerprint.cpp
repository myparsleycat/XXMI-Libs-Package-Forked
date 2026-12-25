#include "TextureFingerprint.h"
#include <DirectXTex.h>

#include <algorithm>
#include <cstdlib>
#include <format>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

bool TextureFingerprint::supports_format(DXGI_FORMAT format)
{
	auto type = DirectX::FormatDataType(format);
	return (type == DirectX::FORMAT_TYPE_UNORM || type == DirectX::FORMAT_TYPE_FLOAT) &&
		!DirectX::IsDepthStencil(format) && !DirectX::IsPlanar(format, true);
}

bool TextureFingerprint::requires_format(DXGI_FORMAT format)
{
	return DirectX::FormatDataType(format) == DirectX::FORMAT_TYPE_FLOAT;
}

std::optional<TextureFingerprint> TextureFingerprint::parse(std::wstring_view text)
{
	TextureFingerprint result;
	if (!text.starts_with(L"v1:") || text.size() != 3 + 2 * result.rgba.size())
		return {};
	text.remove_prefix(3);
	auto digit = [](wchar_t c) -> unsigned {
		if (c >= L'0' && c <= L'9') return c - L'0';
		if (c >= L'a' && c <= L'f') return c - L'a' + 10;
		if (c >= L'A' && c <= L'F') return c - L'A' + 10;
		return 16;
	};
	for (auto &byte : result.rgba) {
		unsigned hi = digit(text[0]), lo = digit(text[1]);
		if ((hi | lo) >= 16)
			return {};
		byte = uint8_t(hi * 16 + lo);
		text.remove_prefix(2);
	}
	return result;
}

std::string TextureFingerprint::encode() const
{
	static constexpr char digits[] = "0123456789abcdef";
	std::string result = "v1:";
	result.reserve(3 + 2 * rgba.size());
	for (auto byte : rgba) {
		result += digits[byte >> 4];
		result += digits[byte & 15];
	}
	return result;
}

unsigned TextureFingerprint::default_distance() const
{
	for (size_t channel = 0; channel < 4; ++channel) {
		uint8_t low = 255, high = 0;
		for (size_t i = channel; i < rgba.size(); i += 4) {
			low = (std::min)(low, rgba[i]);
			high = (std::max)(high, rgba[i]);
		}
		if (high - low > 2)
			return 64;
	}
	return 0;
}

unsigned TextureFingerprint::distance(const TextureFingerprint &other) const
{
#if defined(_M_X64) || defined(__SSE2__)
	auto sum = _mm_setzero_si128();
	for (size_t i = 0; i < rgba.size(); i += 16) {
		auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba.data() + i));
		auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(other.rgba.data() + i));
		sum = _mm_add_epi64(sum, _mm_sad_epu8(a, b));
	}
	return _mm_cvtsi128_si32(_mm_add_epi64(sum, _mm_srli_si128(sum, 8)));
#else
	unsigned sum = 0;
	for (size_t i = 0; i < rgba.size(); ++i)
		sum += std::abs(int(rgba[i]) - other.rgba[i]);
	return sum;
#endif
}

std::string TextureHash::log_field(unsigned mip) const
{
	if (auto *fp = std::get_if<TextureFingerprint>(&value))
		return std::format(" fingerprint={} fp_mip={:02}", fp->encode(), mip);
	return std::format(" dhash={:016x}", std::get<uint64_t>(value));
}
