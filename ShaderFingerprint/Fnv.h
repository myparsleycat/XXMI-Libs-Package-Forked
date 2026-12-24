#pragma once

#include <cstddef>
#include <cstdint>

inline constexpr uint64_t FNV_64_PRIME = 0x100000001b3ULL;

inline uint64_t fnv_64_buf(const void *buf, size_t len, uint64_t hash = 0)
{
	const auto *bytes = static_cast<const uint8_t *>(buf);
	for (size_t i = 0; i < len; ++i)
		hash = (hash * FNV_64_PRIME) ^ bytes[i];
	return hash;
}
