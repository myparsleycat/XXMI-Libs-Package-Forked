#pragma once

#include <dxgiformat.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

struct TextureFingerprint {
	static constexpr unsigned max_distance = 64 * 255;
	std::array<uint8_t, 64> rgba;

	static bool supports_format(DXGI_FORMAT format);
	static bool requires_format(DXGI_FORMAT format);
	static std::optional<TextureFingerprint> parse(std::wstring_view text);
	std::string encode() const;
	unsigned default_distance() const;
	unsigned distance(const TextureFingerprint &other) const;
};

struct TextureHash {
	std::variant<uint64_t, TextureFingerprint> value;

	bool is_fingerprint() const { return std::holds_alternative<TextureFingerprint>(value); }
	size_t size() const { return is_fingerprint() ? sizeof(TextureFingerprint) : sizeof(uint64_t); }
	void read(const void *bytes) {
		std::visit([bytes](auto &dest) { std::memcpy(&dest, bytes, sizeof(dest)); }, value);
	}
	static constexpr int fingerprint_field_size = sizeof(" fingerprint=v1: fp_mip=00") - 1 + 2 * sizeof(TextureFingerprint);
	std::string log_field(unsigned mip) const;
};

struct ID3D11Resource;
struct ID3D11View;

struct FingerprintSample {
	const void *resource = nullptr;
	unsigned mip = 0;
	unsigned mapping = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

	bool operator==(const FingerprintSample&) const = default;
};

struct TextureHashQuery {
	ID3D11Resource *resource = nullptr;
	ID3D11View *view = nullptr;
	TextureHash hash;
	FingerprintSample sample;
	bool known = false;
	bool pending = false;
	// A distance filter without match_format supplies UNKNOWN. Captures have no filter.
	std::optional<DXGI_FORMAT> distance_format;

	bool accepts_format(DXGI_FORMAT format) const {
		return !distance_format || *distance_format == format || !TextureFingerprint::requires_format(format);
	}
};
