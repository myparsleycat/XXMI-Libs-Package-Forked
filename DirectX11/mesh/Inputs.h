#pragma once

#include <cstdint>

namespace Mesh {
enum class Backend : uint32_t { Dx11, Dx12, Vulkan };

struct Slots {
	uint8_t position, uv, blend;
	bool operator==(const Slots &) const = default;
	explicit operator bool() const { return position != uv && position != blend && uv != blend; }
	// D3D11 can bind UVs for identification without declaring them in the shader input layout.
	uint32_t dx11_mask() const { return (1u << position) | (1u << blend); }
	uint32_t mask() const { return dx11_mask() | (1u << uv); }
};

struct UploadId {
	uint64_t version;
	uint32_t hash, bytes;
	bool operator==(const UploadId &) const = default;
};

struct View {
	uint64_t version;
	uint32_t hash, data, bytes;
	UploadId upload() const { return {version, data, bytes}; }
	bool operator==(const View &) const = default;
};
}
