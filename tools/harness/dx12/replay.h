#pragma once

#include <bit>
#include <bitset>
#include <charconv>
#include <d3d11.h>
#include <format>
#include <fstream>
#include <future>
#include <wrl/client.h>
#include "../common/desktop.h"
#include "../../../DirectX11/desktop/Commands.h"
#include "../../../DirectX11/desktop/Pipelines.h"
#include "../../../DirectX11/dx12/PipelineStateJson.h"
#include "../../../DirectX11/TypelessFormat.h"
#include "../../../ShaderFingerprint/Fnv.h"

namespace Replay {
using Microsoft::WRL::ComPtr;
using nlohmann::json;

static bool option(std::string_view arg)
{
	const auto key = arg.substr(0, arg.find('='));
	return key == "replay" || key == "capture-pipelines" || key == "replay-analysis" || key == "image-limit" || key == "frames" || key == "warmup" || key == "min-ms" ||
		key == "dump" || key == "capture" || key == "nodll" || key == "debug" || key == "gpu-debug" ||
		key == "sync" || key == "profile" || key == "times" || key == "block" || key == "lockstep" || key == "dxil";
}

static UINT number(const json &value, UINT limit = UINT_MAX)
{
	if (!value.is_number_unsigned() || value.get<UINT64>() > limit)
		throw std::runtime_error("value outside replay limits: " + value.dump());
	return value.get<UINT>();
}

static std::future<int> capture_frames(UINT count, bool pipelines)
{
	using namespace HarnessDesktop;
	DWORD error;
	HANDLE pipe = open_pipe(&error);
	if (pipe == INVALID_HANDLE_VALUE) {
		printf("replay: cannot open the Desktop channel (%lu)\n", error);
		return {};
	}
	ULONG pid;
	HelloReply info;
	Pong pong;
	Analyse request;
	request.id = GetTickCount64();
	request.frames = uint16_t(count);
	request.max_resources = 1;
	request.readback_mb = pipelines ? 512 : 1;
	request.options = DesktopAnalysis::command_option | (pipelines ? DesktopAnalysis::pipeline_option : 0);
	request.action = ANALYSIS_BEGIN;
	// The pipe thread replies to Ping after it has queued Analyse for the next Present.
	if (!GetNamedPipeServerProcessId(pipe, &pid) || pid != GetCurrentProcessId() ||
		!send(pipe, MessageType::Hello, 1, Hello{"D3D12 harness", 1, 1}) ||
		!receive_as(pipe, MessageType::HelloReply, 1, &info) || info.pid != pid || info.render_api != RENDER_D3D12 ||
		!send(pipe, MessageType::Analyse, 2, request) || !send(pipe, MessageType::Ping, 3, Ping{}) ||
		!receive_as(pipe, MessageType::Pong, 3, &pong)) {
		CloseHandle(pipe);
		puts("replay: the local Desktop channel did not accept the capture");
		return {};
	}
	return std::async(std::launch::async, [pipe, request]() mutable {
		AnalysisState result;
		bool ok = receive_as(pipe, MessageType::AnalysisState, 2, &result);
		request.action = ANALYSIS_QUERY;
		for (UINT id = 4; ok && (result.phase == ANALYSIS_RECORDING || result.phase == ANALYSIS_SAVING); ++id) {
			Sleep(10);
			ok = send(pipe, MessageType::Analyse, id, request) && receive_as(pipe, MessageType::AnalysisState, id, &result);
		}
		CloseHandle(pipe);
		printf("replay analysis: %u frames, %u calls, %u missing, %s %s\n", result.recorded, result.draws, result.missing,
			result.directory.c_str(), result.detail.c_str());
		if (!ok || result.recorded != request.frames)
			return 1;
		if (result.phase == ANALYSIS_PARTIAL && result.detail == "command trace limit reached")
			return 2;
		return result.phase == ANALYSIS_COMPLETE ? 0 : 1;
	});
}

struct Resource {
	ComPtr<ID3D12Resource> object;
	D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
	D3D12_CPU_DESCRIPTOR_HANDLE target{};
	D3D12_CPU_DESCRIPTOR_HANDLE read_only_depth{};
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	D3D12_INDEX_BUFFER_VIEW index{};
	D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{};
	UINT bytes = 0;
	bool depth = false, writable = false, captured = false;
};

struct Slot {
	enum Stage { Vertex, Pixel, Domain, Compute, Output, Hull, Geometry };
	Stage stage;
	UINT reg, stride;
	DXGI_FORMAT format;
	D3D12_SRV_DIMENSION dimension;
	bool raw;
	auto operator<=>(const Slot &other) const = default;
};

struct Shader {
	bool dxil = false;
	std::vector<std::pair<UINT, UINT>> constants;
	std::vector<std::pair<UINT, UINT>> samplers;
};

struct VertexInput {
	UINT slot, offset;
	DXGI_FORMAT format;
	std::string semantic;
	auto operator<=>(const VertexInput &) const = default;
};

struct Pipeline {
	UINT vs, ps, cs, hs, ds, gs, vertices, inputs;
	bool compute, skin, blend;
	std::vector<VertexInput> attributes;
	std::vector<Slot> slots;
	std::vector<DXGI_FORMAT> colors;
	DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
	bool read_only_depth = false;
	auto operator<=>(const Pipeline &) const = default;
};

struct State {
	ComPtr<ID3D12PipelineState> pso;
	ComPtr<ID3D12RootSignature> root;
	std::vector<std::pair<UINT, D3D12_GPU_VIRTUAL_ADDRESS>> constants;
};

struct RootArgument {
	D3D12_ROOT_PARAMETER_TYPE type;
	UINT index;
	UINT64 value;
	UINT offset = 0;
};

struct Command {
	const State *state;
	bool compute;
	D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
	std::vector<RootArgument> arguments;
	UINT args[5]{};
	UINT skin_vertices = 0, tables = 0;
	ID3D12CommandSignature *indirect = nullptr;
	D3D12_INDEX_BUFFER_VIEW ib{};
	std::vector<std::pair<UINT, D3D12_VERTEX_BUFFER_VIEW>> vertices;
	std::vector<D3D12_RESOURCE_BARRIER> barriers;
	std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> targets;
	D3D12_CPU_DESCRIPTOR_HANDLE depth{};
	D3D12_GPU_DESCRIPTOR_HANDLE table{};

	void record(ID3D12GraphicsCommandList *list, ID3D12Resource *indirect_buffer) const
	{
		if (!barriers.empty())
			list->ResourceBarrier(UINT(barriers.size()), barriers.data());
		list->SetPipelineState(state->pso.Get());
		if (compute) {
			list->SetComputeRootSignature(state->root.Get());
			if (table.ptr)
				list->SetComputeRootDescriptorTable(0, table);
			if (skin_vertices)
				list->SetComputeRoot32BitConstant(1, skin_vertices, 0);
			for (auto [index, address] : state->constants)
				list->SetComputeRootConstantBufferView(index, address);
		} else {
			list->SetGraphicsRootSignature(state->root.Get());
			list->IASetPrimitiveTopology(topology);
			for (UINT i = 0; i < tables; ++i)
				list->SetGraphicsRootDescriptorTable(i, table);
			for (auto [index, address] : state->constants)
				list->SetGraphicsRootConstantBufferView(index, address);
			list->OMSetRenderTargets(UINT(targets.size()), targets.data(), FALSE, depth.ptr ? &depth : nullptr);
			for (auto &[slot, view] : vertices)
				list->IASetVertexBuffers(slot, 1, &view);
			if (ib.BufferLocation)
				list->IASetIndexBuffer(&ib);
		}
		for (auto [type, i, value, offset] : arguments) {
			switch (type) {
			case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
				if (compute) list->SetComputeRootDescriptorTable(i, {value});
				else list->SetGraphicsRootDescriptorTable(i, {value});
				break;
			case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
				if (compute) list->SetComputeRoot32BitConstant(i, UINT(value), offset);
				else list->SetGraphicsRoot32BitConstant(i, UINT(value), offset);
				break;
			case D3D12_ROOT_PARAMETER_TYPE_CBV:
				if (compute) list->SetComputeRootConstantBufferView(i, value);
				else list->SetGraphicsRootConstantBufferView(i, value);
				break;
			case D3D12_ROOT_PARAMETER_TYPE_SRV:
				if (compute) list->SetComputeRootShaderResourceView(i, value);
				else list->SetGraphicsRootShaderResourceView(i, value);
				break;
			case D3D12_ROOT_PARAMETER_TYPE_UAV:
				if (compute) list->SetComputeRootUnorderedAccessView(i, value);
				else list->SetGraphicsRootUnorderedAccessView(i, value);
				break;
			}
		}
		if (indirect)
			list->ExecuteIndirect(indirect, 1, indirect_buffer, 0, nullptr, 0);
		else if (compute)
			list->Dispatch(args[0], args[1], args[2]);
		else if (ib.BufferLocation)
			list->DrawIndexedInstanced(args[0], args[1], args[2], INT(args[3]), args[4]);
		else
			list->DrawInstanced(args[0], args[1], args[2], args[3]);
	}
};

static void use(Resource &resource, D3D12_RESOURCE_STATES state, std::vector<D3D12_RESOURCE_BARRIER> &barriers)
{
	if (state != resource.state) {
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Transition = {resource.object.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, resource.state, state};
		barriers.push_back(barrier);
		resource.state = state;
	} else if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
		D3D12_RESOURCE_BARRIER barrier{D3D12_RESOURCE_BARRIER_TYPE_UAV};
		barrier.UAV.pResource = resource.object.Get();
		barriers.push_back(barrier);
	}
}

static void buffer(Resource &r, const json &desc, std::vector<ComPtr<ID3D12Resource>> &uploads, std::ifstream &captured)
{
	r.bytes = number(desc.at("bytes"), 256 << 20);
	const UINT index = desc.value("index", 0u);
	const UINT hash = desc.value("hash", 0u);
	if (desc.value("constant", false)) {
		if (!r.captured || !r.bytes || r.bytes > 65536 || r.bytes % 4 || index || r.writable)
			throw std::runtime_error("invalid captured constant buffer");
		constexpr UINT alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
		const UINT size = (r.bytes + alignment - 1) & ~(alignment - 1);
		r.object.Attach(create_buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
		char *data;
		CHECK(r.object->Map(0, nullptr, reinterpret_cast<void**>(&data)));
		captured.read(data, r.bytes);
		memset(data + r.bytes, 0, size - r.bytes);
		r.object->Unmap(0, nullptr);
		if (!captured)
			throw std::runtime_error("incomplete constant buffer data");
		r.cbv = {r.object->GetGPUVirtualAddress(), size};
		return;
	}
	if (!r.bytes || (r.captured && !hash) || (hash && r.bytes < 4) ||
		(index && ((index != 2 && index != 4) || r.bytes % index || r.bytes < 4)))
		throw std::runtime_error("invalid buffer size or index format");
	r.object.Attach(create_buffer(r.bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
		r.writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE));
	if (index)
		r.index = {r.object->GetGPUVirtualAddress(), r.bytes, index == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
	if (!hash)
		return;
	auto &upload = uploads.emplace_back();
	upload.Attach(create_buffer(r.bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
	UINT suffix[6] = {r.bytes, 0, index ? 2u : 1u};
	std::vector<BYTE> payload;
	if (r.captured) {
		payload.resize(r.bytes);
		if (!captured.read(reinterpret_cast<char*>(payload.data()), r.bytes))
			throw std::runtime_error("incomplete replay buffer data");
		if (crc32c(crc32c(0, payload.data(), r.bytes), suffix, sizeof(suffix)) != hash)
			throw std::runtime_error(std::format("captured buffer does not match {:08x}", hash));
	}
	BYTE *data;
	CHECK(upload->Map(0, nullptr, (void**)&data));
	if (r.captured) {
		memcpy(data, payload.data(), r.bytes);
	} else {
		memset(data, 0, r.bytes);
		if (index) {
			const UINT bias = number(desc.at("bias"), index == 2 ? 65532 : INT_MAX);
			for (UINT offset = 0; offset < r.bytes - 4; offset += index) {
				UINT value = bias + (offset / index) % 3;
				memcpy(data + offset, &value, index);
			}
		}
		crc_forge(data, r.bytes, suffix, sizeof(suffix), hash);
	}
	upload->Unmap(0, nullptr);
	lists[0]->CopyBufferRegion(r.object.Get(), 0, upload.Get(), 0, r.bytes);
}

static void upload_texture(ID3D12Resource *texture, const D3D12_RESOURCE_DESC &desc, UINT hash, bool cube,
	std::vector<ComPtr<ID3D12Resource>> &uploads)
{
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT rows;
	UINT64 row_bytes, bytes;
	device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &row_bytes, &bytes);
	const UINT suffix[] = {UINT(desc.Width), desc.Height, desc.MipLevels, desc.DepthOrArraySize, UINT(desc.Format),
		1, 0, 0, D3D11_BIND_SHADER_RESOURCE, 0, cube ? UINT(D3D11_RESOURCE_MISC_TEXTURECUBE) : 0};
	std::vector<BYTE> pixels(rows * row_bytes);
	// The legacy byte limit includes all slices, even when only subresource zero is uploaded.
	size_t legacy = min(pixels.size(), size_t(desc.Width * desc.Height * desc.DepthOrArraySize));
	if (legacy < 4 || (pixels.size() > legacy && pixels.size() - legacy < 4))
		throw std::runtime_error("image is too small for a texture hash");
	crc_forge(pixels.data(), legacy, suffix, sizeof(suffix), hash);
	if (pixels.size() > legacy)
		crc_forge(pixels.data(), pixels.size(), suffix, sizeof(suffix), hash);
	auto &upload = uploads.emplace_back();
	upload.Attach(create_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
	BYTE *data = nullptr;
	CHECK(upload->Map(0, nullptr, (void**)&data));
	for (UINT i = 0; i < rows; ++i)
		memcpy(data + i * footprint.Footprint.RowPitch, pixels.data() + i * row_bytes, row_bytes);
	upload->Unmap(0, nullptr);
	D3D12_TEXTURE_COPY_LOCATION dst{texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
	D3D12_TEXTURE_COPY_LOCATION src{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
	src.PlacedFootprint = footprint;
	lists[0]->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
	transition(lists[0], texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON, 0);
}

static void image(Resource &r, const json &desc, D3D12_CPU_DESCRIPTOR_HANDLE &rt, D3D12_CPU_DESCRIPTOR_HANDLE &ds,
	std::vector<ComPtr<ID3D12Resource>> &uploads, UINT limit, UINT64 &remaining)
{
	r.depth = desc.value("depth", false);
	const bool color = desc.value("target", false);
	const auto dimension = D3D12_SRV_DIMENSION(desc.value("dimension", UINT(D3D12_SRV_DIMENSION_TEXTURE2D)));
	const bool cube = dimension == D3D12_SRV_DIMENSION_TEXTURECUBE || dimension == D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
	const bool volume = dimension == D3D12_SRV_DIMENSION_TEXTURE3D;
	if (dimension != D3D12_SRV_DIMENSION_TEXTURE2D && (color || r.depth || r.writable ||
			(!volume && !cube && dimension != D3D12_SRV_DIMENSION_TEXTURE2DARRAY)))
		throw std::runtime_error("unsupported image dimension");
	D3D12_RESOURCE_DESC image{};
	image.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	const UINT maximum = volume ? D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION : D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
	const UINT width = number(desc.at("width"), maximum);
	const UINT height = number(desc.at("height"), maximum);
	if (!width || !height || (cube && width != height) || (volume && desc.value("hash", 0u)))
		throw std::runtime_error("invalid image size or hash");
	const UINT scale = max(max(width, height), limit);
	image.Width = max(1u, (width * limit + scale / 2) / scale);
	image.Height = max(1u, (height * limit + scale / 2) / scale);
	const UINT layer = r.depth && desc.contains("depth_layer")
		? number(desc.at("depth_layer"), D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION - 1) : 0;
	image.DepthOrArraySize = cube ? 6 : UINT16(layer + 1);
	image.SampleDesc.Count = 1;
	r.format = DXGI_FORMAT(number(desc.at("format"), 191));
	if (r.depth) {
		if (color || r.writable)
			throw std::runtime_error("incompatible depth resource");
		switch (r.format) {
		case DXGI_FORMAT_D16_UNORM: image.Format = DXGI_FORMAT_R16_TYPELESS; break;
		case DXGI_FORMAT_D32_FLOAT: image.Format = DXGI_FORMAT_R32_TYPELESS; break;
		case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: image.Format = DXGI_FORMAT_R32G8X24_TYPELESS; break;
		case DXGI_FORMAT_D24_UNORM_S8_UINT: image.Format = DXGI_FORMAT_R24G8_TYPELESS; break;
		default: throw std::runtime_error("unsupported depth format");
		}
		image.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	} else {
		D3D12_FEATURE_DATA_FORMAT_SUPPORT support{r.format};
		UINT required = (volume ? D3D12_FORMAT_SUPPORT1_TEXTURE3D : D3D12_FORMAT_SUPPORT1_TEXTURE2D) |
			D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
		if (color) {
			image.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
			required |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
		}
		if (r.writable) {
			image.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
			required |= D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
		}
		if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
			(support.Support1 & required) != required)
			r.format = DXGI_FORMAT_R8G8B8A8_UNORM;
		image.Format = r.format;
		if (color) {
			// Frame Analysis reports the view format. The description hash can disambiguate the resource format.
			const DXGI_FORMAT typeless = MakeTypeless(r.format);
			const D3D11_TEXTURE2D_DESC candidate{width, height, desc.value("mips", 1u), 1, typeless,
				{1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET |
					(r.writable ? UINT(D3D11_BIND_UNORDERED_ACCESS) : 0)};
			if (typeless == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
				(desc.contains("description_hash") && crc32c(0, &candidate, sizeof(candidate)) == number(desc.at("description_hash"))))
				image.Format = typeless;
		}
	}
	if ((image.Format >= DXGI_FORMAT_BC1_TYPELESS && image.Format <= DXGI_FORMAT_BC5_SNORM) ||
		(image.Format >= DXGI_FORMAT_BC6H_TYPELESS && image.Format <= DXGI_FORMAT_BC7_UNORM_SRGB)) {
		image.Width = (image.Width + 3) & ~3ull;
		image.Height = (image.Height + 3) & ~3u;
	}
	if (desc.value("hash", 0u) && image.Width * image.Height < 4) {
		// Legacy hashing counts all array slices. Keep the sampled mip at its original size when one slice holds a hash.
		if (dimension == D3D12_SRV_DIMENSION_TEXTURE2DARRAY) {
			image.MipLevels = 1;
			UINT rows;
			UINT64 row_bytes;
			device->GetCopyableFootprints(&image, 0, 1, 0, nullptr, &rows, &row_bytes, nullptr);
			if (row_bytes * rows >= 4)
				image.DepthOrArraySize = UINT16(row_bytes / image.Width);
		}
		if (image.Width * image.Height * image.DepthOrArraySize < 4)
			image.Width = image.Height = 2;
	}
	UINT levels = desc.value("mips", 1u);
	if (!levels || levels > D3D12_REQ_MIP_LEVELS)
		throw std::runtime_error("invalid mip count");
	image.MipLevels = UINT16(min(levels, UINT(std::bit_width(max(UINT(image.Width), image.Height)))));
	const UINT64 allocation = device->GetResourceAllocationInfo(0, 1, &image).SizeInBytes;
	if (allocation > remaining)
		throw std::runtime_error("image budget exceeded, lower image-limit");
	remaining -= allocation;
	D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
	CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &image, r.state, nullptr, IID_PPV_ARGS(&r.object)));
	if (r.depth) {
		r.target = ds;
		D3D12_DEPTH_STENCIL_VIEW_DESC dsv{r.format, D3D12_DSV_DIMENSION_TEXTURE2D};
		if (layer) {
			dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
			dsv.Texture2DArray.FirstArraySlice = layer;
			dsv.Texture2DArray.ArraySize = 1;
		}
		device->CreateDepthStencilView(r.object.Get(), &dsv, ds);
		ds.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
		r.read_only_depth = ds;
		dsv.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
		if (r.format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || r.format == DXGI_FORMAT_D24_UNORM_S8_UINT)
			dsv.Flags |= D3D12_DSV_FLAG_READ_ONLY_STENCIL;
		device->CreateDepthStencilView(r.object.Get(), &dsv, ds);
		ds.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
	} else if (color) {
		r.target = rt;
		D3D12_RENDER_TARGET_VIEW_DESC rtv{r.format, D3D12_RTV_DIMENSION_TEXTURE2D};
		device->CreateRenderTargetView(r.object.Get(), &rtv, rt);
		rt.ptr += rtv_size;
	} else if (!r.writable && desc.value("hash", 0u)) {
		upload_texture(r.object.Get(), image, desc.at("hash"), cube, uploads);
	}
}

static void descriptor(ID3D12Resource *resource, Slot slot, const json &view, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	const UINT offset = view.value("offset", 0u), bytes = view.value("bytes", slot.stride);
	if (slot.stage == Slot::Output) {
		D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
		if (slot.stride) {
			uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
			uav.Buffer.FirstElement = offset / slot.stride;
			uav.Buffer.NumElements = bytes / slot.stride;
			if (slot.raw) {
				uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
				uav.Format = DXGI_FORMAT_R32_TYPELESS;
			} else {
				uav.Buffer.StructureByteStride = slot.stride;
			}
		} else {
			switch (slot.dimension) {
			case D3D12_SRV_DIMENSION_TEXTURE2D:
				uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
				break;
			case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
				uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
				uav.Texture2DArray.ArraySize = 1;
				break;
			case D3D12_SRV_DIMENSION_TEXTURE3D:
				uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
				uav.Texture3D.WSize = 1;
				break;
			default: throw std::runtime_error("unsupported replay UAV dimension");
			}
			uav.Format = slot.format;
		}
		device->CreateUnorderedAccessView(resource, nullptr, &uav, dest);
	} else {
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		if (slot.stride) {
			srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
			srv.Buffer.FirstElement = offset / slot.stride;
			srv.Buffer.NumElements = bytes / slot.stride;
			if (slot.raw) {
				srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
				srv.Format = DXGI_FORMAT_R32_TYPELESS;
			} else {
				srv.Buffer.StructureByteStride = slot.stride;
			}
		} else {
			srv.ViewDimension = slot.dimension;
			switch (slot.dimension) {
			case D3D12_SRV_DIMENSION_TEXTURE2D:
				if (resource && view.contains("mip"))
					srv.Texture2D.MostDetailedMip = min(number(view.at("mip")), UINT(resource->GetDesc().MipLevels - 1));
				srv.Texture2D.MipLevels = UINT_MAX;
				break;
			case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
				srv.Texture2DArray.MipLevels = UINT_MAX;
				srv.Texture2DArray.ArraySize = 1;
				break;
			case D3D12_SRV_DIMENSION_TEXTURE3D: srv.Texture3D.MipLevels = UINT_MAX; break;
			case D3D12_SRV_DIMENSION_TEXTURECUBE: srv.TextureCube.MipLevels = UINT_MAX; break;
			case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
				srv.TextureCubeArray.MipLevels = UINT_MAX;
				srv.TextureCubeArray.NumCubes = 1;
				break;
			default: throw std::runtime_error("unsupported SRV dimension");
			}
			switch (slot.format) {
			case DXGI_FORMAT_D16_UNORM: srv.Format = DXGI_FORMAT_R16_UNORM; break;
			case DXGI_FORMAT_D32_FLOAT: srv.Format = DXGI_FORMAT_R32_FLOAT; break;
			case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: srv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
			case DXGI_FORMAT_D24_UNORM_S8_UINT: srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
			default: srv.Format = slot.format;
			}
		}
		device->CreateShaderResourceView(resource, &srv, dest);
	}
}

static const char *component(DXGI_FORMAT format)
{
	switch (format) {
	case DXGI_FORMAT_R32G32B32A32_SINT:
	case DXGI_FORMAT_R32G32_SINT:
	case DXGI_FORMAT_R32_SINT: return "int";
	case DXGI_FORMAT_R32G32B32A32_UINT:
	case DXGI_FORMAT_R32G32_UINT:
	case DXGI_FORMAT_R32_UINT: return "uint";
	default: return "float";
	}
}

static void create_pipeline(const Pipeline &p, State &state, const std::map<UINT, Shader> &shaders,
	D3D12_GPU_VIRTUAL_ADDRESS constants)
{
	std::vector<D3D12_DESCRIPTOR_RANGE> ranges[3];
	std::string declarations[4], inputs[4], sample_texture[4], coordinates[4], outputs;
	for (UINT i = 0; i < p.slots.size(); ++i) {
		auto slot = p.slots[i];
		bool output = slot.stage == Slot::Output;
		auto stage = output ? Slot::Compute : slot.stage;
		auto type = output ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[p.compute ? 0 : stage].push_back({type, 1, slot.reg, 0, i});
		std::string name = std::format("{}{}", output ? 'u' : 't', slot.reg);
		auto &decl = declarations[stage];
		if (slot.raw) {
			decl += std::format("{}ByteAddressBuffer {} : register({});\n", output ? "RW" : "", name, name);
		} else if (slot.stride) {
			decl += std::format("struct S{} {{ uint data[{}]; }};\n", name, slot.stride / 4);
			decl += std::format("{}StructuredBuffer<S{}> {} : register({});\n", output ? "RW" : "", name, name, name);
		} else {
			const char *shape;
			switch (slot.dimension) {
			case D3D12_SRV_DIMENSION_TEXTURE2D: shape = "2D"; break;
			case D3D12_SRV_DIMENSION_TEXTURE2DARRAY: shape = "2DArray"; break;
			case D3D12_SRV_DIMENSION_TEXTURE3D: shape = "3D"; break;
			case D3D12_SRV_DIMENSION_TEXTURECUBE: shape = "Cube"; break;
			case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY: shape = "CubeArray"; break;
			default: throw std::runtime_error("unsupported shader image dimension");
			}
			decl += std::format("{}Texture{}<{}4> {} : register({});\n",
				output ? "RW" : "", shape, component(slot.format), name, name);
		}
		if (slot.raw) {
			if (output)
				outputs += name + ".Store(0, value);\n";
			else
				inputs[stage] += "value += " + name + ".Load(0);\n";
		} else if (output) {
			if (slot.stride)
				outputs += name + (p.skin ? "[id.x]" : "[0]") + ".data[0] = value;\n";
			else
				outputs += std::format("{}[{}] = value & 255;\n", name,
					slot.dimension == D3D12_SRV_DIMENSION_TEXTURE2D ? "uint2(0,0)" : "uint3(0,0,0)");
		} else if (slot.stride) {
			inputs[stage] += "value += " + name + (p.skin && slot.reg < 2 ? "[id.x]" : "[0]") + ".data[0];\n";
		} else {
			const bool flat = slot.dimension == D3D12_SRV_DIMENSION_TEXTURE2D;
			const bool cube = slot.dimension == D3D12_SRV_DIMENSION_TEXTURECUBE;
			const bool cubes = slot.dimension == D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
			if (cube || cubes) {
				inputs[stage] += std::format("{{ uint w,h,n; {}.GetDimensions(w,h{}); value += w; }}\n", name, cubes ? ",n" : "");
			} else {
				inputs[stage] += std::format("value += asuint({}.Load({}).x);\n", name,
					flat ? "int3(0,0,0)" : "int4(0,0,0,0)");
			}
			if ((sample_texture[stage].empty() || flat) && std::string_view(component(slot.format)) == "float") {
				sample_texture[stage] = name;
				coordinates[stage] = flat ? "float2(0,0)" : cubes ? "float4(1,0,0,0)" : cube ? "float3(1,0,0)" : "float3(0,0,0)";
			}
		}
	}
	D3D12_ROOT_PARAMETER params[32]{};
	static constexpr D3D12_SHADER_VISIBILITY visibility[] = {D3D12_SHADER_VISIBILITY_VERTEX,
		D3D12_SHADER_VISIBILITY_PIXEL, D3D12_SHADER_VISIBILITY_DOMAIN, D3D12_SHADER_VISIBILITY_ALL};
	D3D12_ROOT_SIGNATURE_DESC root{};
	root.pParameters = params;
	if (!p.compute)
		root.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	for (UINT i = 0; i < ARRAYSIZE(ranges); ++i) {
		if (ranges[i].empty())
			continue;
		auto &param = params[root.NumParameters++];
		param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		param.DescriptorTable = {UINT(ranges[i].size()), ranges[i].data()};
		param.ShaderVisibility = visibility[p.compute ? Slot::Compute : i];
	}
	if (p.skin) {
		auto &param = params[root.NumParameters++];
		param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		param.Constants.Num32BitValues = 1;
	}
	std::vector<D3D12_STATIC_SAMPLER_DESC> samplers;
	bool dxil = use_dxil;
	const UINT ids[] = {p.vs, p.ps, p.ds, p.cs};
	for (UINT stage = 0; stage < ARRAYSIZE(ids); ++stage) {
		auto shader = shaders.find(ids[stage]);
		if (shader == shaders.end())
			continue;
		dxil |= shader->second.dxil;
		auto &decl = declarations[stage];
		for (auto [reg, size] : shader->second.constants) {
			if (p.skin && !reg)
				continue;
			if (root.NumParameters == ARRAYSIZE(params))
				throw std::runtime_error("too many constant buffers");
			auto &param = params[root.NumParameters];
			param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			param.Descriptor.ShaderRegister = reg;
			param.ShaderVisibility = visibility[stage];
			state.constants.emplace_back(root.NumParameters++, constants + (stage * 14 + reg) * 65536);
			decl += std::format("cbuffer C{} : register(b{}) {{ ", reg, reg);
			if (size > 16)
				decl += std::format("uint4 head{}[{}]; ", reg, (size - 1) / 16);
			decl += std::format("uint{} tail{}; }};\n", (size / 4 - 1) % 4 + 1, reg);
			inputs[stage] += std::format("value += tail{}.x;\n", reg);
		}
		for (auto [reg, mode] : shader->second.samplers) {
			if (sample_texture[stage].empty())
				throw std::runtime_error("sampler without a float texture");
			bool compare = mode == 2;
			auto &sampler = samplers.emplace_back();
			sampler.Filter = compare ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
			sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
			sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
			sampler.MaxLOD = D3D12_FLOAT32_MAX;
			sampler.ShaderRegister = reg;
			sampler.ShaderVisibility = visibility[stage];
			decl += std::format("Sampler{}State s{} : register(s{});\n", compare ? "Comparison" : "", reg, reg);
			inputs[stage] += std::format("value += asuint({}.{}(s{}, {}, 0).x);\n",
				sample_texture[stage], compare ? "SampleCmpLevelZero" : "SampleLevel", reg, coordinates[stage]);
		}
	}
	root.NumStaticSamplers = UINT(samplers.size());
	root.pStaticSamplers = samplers.data();
	ComPtr<ID3DBlob> blob, errors;
	CHECK(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
	CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&state.root)));

	if (p.compute) {
		std::string source = declarations[Slot::Compute];
		if (p.skin)
			source += "cbuffer Count : register(b0) { uint count; };\n[numthreads(64,1,1)]\n";
		else
			source += "[numthreads(1,1,1)]\n";
		source += "void cs(uint3 id:SV_DispatchThreadID) {";
		source += p.skin ? "if (id.x >= count) return;" : "if (any(id)) return;";
		if (outputs.empty()) {
			source.insert(0, "groupshared uint sink;\n");
			outputs = "InterlockedAdd(sink, value);";
		}
		source += "uint value = VARIANT;\n" + inputs[Slot::Compute] + outputs + "}";
		ComPtr<ID3DBlob> cs;
		// DXIL preserves the four-byte skin b0 and group-shared writes when no UAV was captured.
		cs.Attach(compile_dxil(source.c_str(), "cs", "cs_6_0", p.cs));
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = state.root.Get();
		desc.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
		CHECK(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&state.pso)));
		return;
	}

	std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
	std::string vs = declarations[Slot::Vertex] + "float4 vs(uint id:SV_VertexID";
	for (UINT mask = p.inputs; mask; mask &= mask - 1) {
		unsigned slot = std::countr_zero(mask);
		// A shader may be shared by layouts that pack its inputs into fewer streams.
		UINT stream = p.vertices & (1u << slot) ? slot : std::countr_zero(p.vertices);
		auto input = std::ranges::find(p.attributes, slot, &VertexInput::slot);
		if (input != p.attributes.end()) {
			layout.push_back({input->semantic.c_str(), 0, input->format, stream, input->offset});
			vs += std::format(", float4 v{}:{}0", slot, input->semantic);
			inputs[Slot::Vertex] += std::format("value += asuint(v{}.x);\n", slot);
		} else {
			const UINT index = p.attributes.empty() ? slot : slot + 1;
			layout.push_back({"TEXCOORD", index, DXGI_FORMAT_R32_UINT, stream});
			vs += std::format(", uint v{}:TEXCOORD{}", slot, index);
			inputs[Slot::Vertex] += std::format("value += v{};\n", slot);
		}
	}
	vs += ") : SV_Position { uint value = VARIANT;\n" + inputs[Slot::Vertex] +
		"float2 xy = float2(id%3==1, id%3==2)*0.125 - 0.0625;"
		"return float4(xy, float(value & 65535)/65536.0, 1); }";
	std::string ps = declarations[Slot::Pixel] +
		(p.colors.empty() ? "void ps(float4 p:SV_Position) {" : std::string(component(p.colors.front())) + "4 ps() : SV_Target {") +
		"uint value = VARIANT;\n" + inputs[Slot::Pixel] +
		(p.colors.empty() ? "clip(p.x + float(value & 65535)-0.5); }" :
		 "return float4(float3(value & 255, (value >> 8) & 255, (value >> 16) & 255)/255.0, 1); }");
	ComPtr<ID3DBlob> vertex, pixel;
	// A partially observed pipeline still needs a single bytecode format across its graphics stages.
	auto compile_stage = dxil ? compile_dxil : compile;
	vertex.Attach(compile_stage(vs.c_str(), "vs", "vs_5_0", p.vs));
	pixel.Attach(compile_stage(ps.c_str(), "ps", "ps_5_0", p.ps));
	D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
	desc.pRootSignature = state.root.Get();
	desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
	desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
	auto &blend = desc.BlendState.RenderTarget[0];
	blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	if (p.blend) {
		blend.BlendEnable = TRUE;
		blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
		blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	}
	desc.SampleMask = UINT_MAX;
	desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	desc.RasterizerState.DepthClipEnable = TRUE;
	desc.InputLayout = {layout.data(), UINT(layout.size())};
	desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	ComPtr<ID3DBlob> hull, domain;
	if (p.ds) {
		const std::string patch = R"(
			struct Vertex { float4 p : SV_Position; };
			struct Factors { float edges[3]:SV_TessFactor; float inner:SV_InsideTessFactor; };
			Factors constants(InputPatch<Vertex,3> points) {
				Factors f = { 1, 1, 1, 1 };
				return f;
			}
			[domain("tri")][partitioning("integer")][outputtopology("triangle_cw")]
			[outputcontrolpoints(3)][patchconstantfunc("constants")]
			Vertex hs(InputPatch<Vertex,3> points, uint i:SV_OutputControlPointID) { return points[i]; }
		)";
		const std::string ds = declarations[Slot::Domain] + patch +
			"[domain(\"tri\")] float4 ds(Factors f, float3 uv:SV_DomainLocation, const OutputPatch<Vertex,3> v):SV_Position {"
			"uint value = VARIANT;" + inputs[Slot::Domain] +
			"float4 p = uv.x*v[0].p + uv.y*v[1].p + uv.z*v[2].p; p.z = float(value & 255)/256; return p; }";
		hull.Attach(compile_stage(patch.c_str(), "hs", "hs_5_0", p.hs));
		domain.Attach(compile_stage(ds.c_str(), "ds", "ds_5_0", p.ds));
		desc.HS = {hull->GetBufferPointer(), hull->GetBufferSize()};
		desc.DS = {domain->GetBufferPointer(), domain->GetBufferSize()};
		desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
	}
	desc.NumRenderTargets = UINT(p.colors.size());
	std::copy(p.colors.begin(), p.colors.end(), desc.RTVFormats);
	desc.SampleDesc.Count = 1;
	if (p.depth) {
		desc.DSVFormat = p.depth;
		desc.DepthStencilState.DepthEnable = TRUE;
		desc.DepthStencilState.DepthWriteMask = p.read_only_depth ? D3D12_DEPTH_WRITE_MASK_ZERO : D3D12_DEPTH_WRITE_MASK_ALL;
		desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
	}
	CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&state.pso)));
}

}

#include "original.h"

namespace Replay {
class Scene {
	OriginalPipelines originals;
	bool native = false;
	struct Frame {
		std::vector<UINT> boundaries;
		std::vector<ID3D12CommandList*> batches;
		std::vector<D3D12_RESOURCE_BARRIER> finish;
		std::vector<std::pair<Resource*, Resource*>> copies;
		Resource *screen = nullptr;
		D3D12_BOX copy_region{};

		UINT lists() const { return UINT(batches.size()); }
	};
	std::vector<Resource> resources;
	std::map<UINT, Shader> shaders;
	ComPtr<ID3D12Resource> constants;
	std::map<Pipeline, State> pipelines;
	std::map<std::vector<UINT>, D3D12_GPU_DESCRIPTOR_HANDLE> tables;
	std::vector<Command> commands;
	std::vector<Frame> cycle;
	std::map<UINT, ComPtr<ID3D12GraphicsCommandList>> command_lists;
	ComPtr<ID3D12DescriptorHeap> rtvs, dsvs;
	ComPtr<ID3D12CommandSignature> signatures[3];
	ComPtr<ID3D12Resource> arguments;
	UINT cursor = 0;
	UINT64 work = 0;

	ID3D12CommandSignature *signature(D3D12_INDIRECT_ARGUMENT_TYPE type)
	{
		if (!arguments) {
			UINT args[5] = {1, 1, 1, 0, 0};
			arguments.Attach(create_buffer(sizeof(args), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
			void *data;
			CHECK(arguments->Map(0, nullptr, &data));
			memcpy(data, args, sizeof(args));
			arguments->Unmap(0, nullptr);
		}
		auto &result = signatures[type];
		if (!result) {
			D3D12_INDIRECT_ARGUMENT_DESC arg{type};
			D3D12_COMMAND_SIGNATURE_DESC desc{20, 1, &arg};
			CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&result)));
		}
		return result.Get();
	}

	void append(const json &row, const json &views)
	{
		auto &cmd = commands.emplace_back();
		Pipeline p{};
		auto op = row.at("op").get<std::string>();
		const bool indirect = op.ends_with("Indirect");
		if (indirect)
			op.resize(op.size() - 8);
		p.compute = cmd.compute = op == "Dispatch";
		bool indexed = op == "DrawIndexedInstanced";
		if (!p.compute && !indexed && op != "DrawInstanced")
			throw std::runtime_error("unknown replay call");
		auto &args = row.at("args");
		if (!args.is_array() || args.size() != (indirect ? 0 : p.compute ? 3 : indexed ? 5 : 4))
			throw std::runtime_error("invalid replay arguments");
		for (UINT i = 0; i < args.size(); ++i) {
			if (indexed && i == 3) {
				if (!args[i].is_number_integer() || args[i] < INT_MIN || args[i] > INT_MAX)
					throw std::runtime_error("invalid base vertex");
				cmd.args[i] = UINT(args[i].get<INT>());
			} else {
				cmd.args[i] = number(args[i], p.compute ? 65535 : UINT_MAX);
			}
		}
		if (indirect)
			cmd.indirect = signature(p.compute ? D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH :
				indexed ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED : D3D12_INDIRECT_ARGUMENT_TYPE_DRAW);
		UINT64 amount = UINT64(cmd.args[0]) * cmd.args[1];
		if (p.compute)
			amount *= cmd.args[2];
		if (amount > (64 << 20) || (work += amount) > (256 << 20))
			throw std::runtime_error("frame exceeds replay work limit");
		const auto &stages = row.at("shaders");
		p.vs = stages.value("vs", 0u);
		p.ps = stages.value("ps", 0u);
		p.cs = stages.value("cs", 0u);
		p.hs = stages.value("hs", 0u);
		p.ds = stages.value("ds", 0u);
		p.gs = stages.value("gs", 0u);
		if (bool(p.hs) != bool(p.ds) || (!native && p.gs) || (p.ds && p.compute))
			throw std::runtime_error("unsupported graphics stages");
		if (p.ds)
			cmd.topology = D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST;
		p.blend = row.value("blended", false);
		if (indexed) {
			auto &r = resources.at(number(row.at("ib")));
			cmd.ib = r.index;
			UINT stride = r.index.Format == DXGI_FORMAT_R16_UINT ? 2 : 4;
			const UINT64 end = indirect ? 2 : UINT64(cmd.args[0]) + cmd.args[2];
			if (!cmd.ib.BufferLocation || end * stride + (r.captured ? 0 : 4) > r.bytes)
				throw std::runtime_error("index range outside replay buffer");
			use(r, D3D12_RESOURCE_STATE_INDEX_BUFFER, cmd.barriers);
		}
		if (row.contains("vertices")) {
			cmd.skin_vertices = number(row.at("vertices"), 65535 * 64);
			if (!p.compute || !cmd.skin_vertices || cmd.args[0] != (cmd.skin_vertices + 63) / 64 ||
				cmd.args[1] != 1 || cmd.args[2] != 1)
				throw std::runtime_error("invalid skin dispatch");
			p.skin = true;
		}

		bool vs = false, ps = false, ds = false;
		UINT skin_mask = 0;
		std::vector<UINT> table;
		std::map<UINT, D3D12_RESOURCE_STATES> states;
		const Resource unbound;
		for (auto &id : row.at("views")) {
			auto &view = views.at(number(id));
			const bool missing = view.at("resource").is_null();
			UINT resource = missing ? UINT_MAX : number(view.at("resource"));
			const auto &r = missing ? unbound : resources.at(resource);
			const auto role = view.at("role").get<std::string>();
			UINT slot = number(view.at("slot"), 127);
			UINT bytes = 0, offset = 0, stride = 0;
			if (missing) {
				stride = number(view.at("stride"), 2048);
				if ((!role.ends_with("-t") && role != "cs-u" && !(native && role == "ps-u")) || stride % 4)
					throw std::runtime_error("invalid null descriptor");
			} else if (r.bytes) {
				offset = number(view.at("offset"), r.bytes);
				bytes = number(view.at("bytes"), r.bytes - offset);
				stride = number(view.at("stride"), 2048);
				if (!bytes || (!stride && !(native && role == "vb")) || r.index.BufferLocation || r.cbv.BufferLocation)
					throw std::runtime_error("invalid buffer view");
			}
			D3D12_RESOURCE_STATES state;
			if (role == "vb") {
				if (p.compute || slot >= 32 || !bytes || (p.vertices & (1u << slot)))
					throw std::runtime_error("invalid vertex buffer slot");
				p.vertices |= 1u << slot;
				cmd.vertices.push_back({slot, {r.object->GetGPUVirtualAddress() + offset, bytes, stride}});
				state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
			} else if (role == "o" || role == "oD") {
				if (p.compute || !r.target.ptr || r.depth != (role == "oD"))
					throw std::runtime_error("invalid output view");
				if (r.depth) {
					p.depth = r.format;
					p.read_only_depth = view.value("read_only", false);
					cmd.depth = p.read_only_depth ? r.read_only_depth : r.target;
					state = p.read_only_depth ? D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATE_DEPTH_WRITE;
				} else {
					if (slot != p.colors.size() || slot >= 8)
						throw std::runtime_error("nonconsecutive color targets");
					p.colors.push_back(r.format);
					cmd.targets.push_back(r.target);
					state = D3D12_RESOURCE_STATE_RENDER_TARGET;
					if (!slot && (r.format == DXGI_FORMAT_R8G8B8A8_UNORM || r.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
						cycle.back().screen = &resources[resource];
				}
			} else {
				bool output = p.compute ? role == "cs-u" || role == "skin" : native && role == "ps-u";
				bool input = p.compute ? role == "cs-t" : role == "vs-t" || role == "ps-t" || (p.ds && role == "ds-t") ||
					(native && ((p.hs && role == "hs-t") || (p.gs && role == "gs-t")));
				if ((!output && !input) ||
					(output && ((!missing && !r.writable) || slot >= 64)) ||
					(bytes && (stride % 4 || bytes % stride || offset % stride)))
					throw std::runtime_error("unsupported shader view: " + role);
				if (p.skin && (output || slot < 2)) {
					if (!bytes || bytes / stride != cmd.skin_vertices || (output && (slot || role != "skin")))
						throw std::runtime_error("skin view does not cover the vertices");
					skin_mask |= output ? 4u : 1u << slot;
				}
				auto stage = output ? Slot::Output : p.compute ? Slot::Compute :
					role == "gs-t" ? Slot::Geometry : role == "hs-t" ? Slot::Hull :
					role == "ds-t" ? Slot::Domain : role == "vs-t" ? Slot::Vertex : Slot::Pixel;
				vs |= stage == Slot::Vertex;
				ps |= stage == Slot::Pixel;
				ds |= stage == Slot::Domain;
				auto format = missing ? DXGI_FORMAT(number(view.at("format"), 191)) : r.format;
				if (r.target.ptr && (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) {
					format = DXGI_FORMAT(number(view.at("format")));
					if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
						throw std::runtime_error("incompatible color view");
				}
				bool raw = view.value("raw", false);
				if (raw && stride != 4)
					throw std::runtime_error("invalid raw buffer stride");
				auto dimension = D3D12_SRV_DIMENSION(view.value("dimension", UINT(D3D12_SRV_DIMENSION_TEXTURE2D)));
				p.slots.push_back({stage, slot, stride, format, dimension, raw});
				table.push_back(id.get<UINT>());
				state = output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS :
					stage == Slot::Pixel ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			}
			if (missing)
				continue;
			auto &combined = states[resource];
			constexpr UINT writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			if (combined && state != combined && ((state | combined) & writes))
				throw std::runtime_error("simultaneous read and write of one resource");
			combined |= state;
		}
		if (p.skin && skin_mask != 7)
			throw std::runtime_error("incomplete skin bindings");
		for (auto [id, state] : states)
			use(resources[id], state, cmd.barriers);
		if (native) {
			cmd.skin_vertices = 0;
			originals.arguments(cmd, row, p, views, table, resources, shaders, constants->GetGPUVirtualAddress(), cursor);
			return;
		}
		if (!table.empty()) {
			auto [it, inserted] = tables.try_emplace(std::move(table));
			if (inserted) {
				if (p.slots.size() > GPU_HEAP_DESCRIPTORS - cursor)
					throw std::runtime_error("descriptor heap exhausted");
				it->second.ptr = gpu_heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(cursor) * view_size;
				for (UINT i = 0; i < p.slots.size(); ++i) {
					const auto &view = views[it->first[i]];
					const auto &id = view.at("resource");
					auto *object = id.is_null() ? nullptr : resources[id.get<UINT>()].object.Get();
					descriptor(object, p.slots[i], view,
						{gpu_heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(cursor++) * view_size});
				}
			}
			cmd.table = it->second;
		}
		cmd.tables = UINT(vs) + UINT(ps) + UINT(ds);
		if (p.vertices)
			p.inputs = number(row.at("inputs"));
		if (row.contains("attributes")) {
			UINT available = p.inputs;
			for (const auto &a : row.at("attributes")) {
				const UINT slot = number(a.at("slot"), 31);
				const auto semantic = a.at("semantic").get<std::string>();
				const auto format = DXGI_FORMAT(number(a.at("format"), DXGI_FORMAT_R32_FLOAT));
				if (!(available & (1u << slot)) || (semantic != "POSITION" && semantic != "TEXCOORD" && semantic != "COLOR") ||
					(format != DXGI_FORMAT_R32G32B32A32_FLOAT && format != DXGI_FORMAT_R32G32B32_FLOAT &&
					 format != DXGI_FORMAT_R32G32_FLOAT && format != DXGI_FORMAT_R16G16_FLOAT && format != DXGI_FORMAT_R32_FLOAT))
					throw std::runtime_error("unsupported replay vertex input");
				available &= ~(1u << slot);
				p.attributes.push_back({slot, number(a.at("offset"), 2047), format, semantic});
			}
		}
		auto [it, added] = pipelines.try_emplace(std::move(p));
		if (added)
			create_pipeline(it->first, it->second, shaders, constants ? constants->GetGPUVirtualAddress() : 0);
		cmd.state = &it->second;
	}

	void append_frame(const json &frame, const json &views)
	{
		const auto &calls = frame.at("calls");
		if (!calls.is_array() || calls.empty() || calls.size() > 50000 || commands.size() + calls.size() > 240000)
			throw std::runtime_error("invalid replay frame or too many calls");
		auto &plan = cycle.emplace_back();
		std::bitset<1024> recorded;
		UINT last = UINT_MAX;
		work = 0;
		for (auto &row : calls) {
			UINT id = number(row.at("list"), UINT(recorded.size() - 1));
			if (id != last) {
				last = id;
				if (recorded.test(id))
					throw std::runtime_error("interleaved command list recordings");
				recorded.set(id);
				auto &list = command_lists[id];
				if (!list) {
					CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames[0].allocators[0],
						nullptr, IID_PPV_ARGS(&list)));
					CHECK(list->Close());
				}
				plan.batches.push_back(list.Get());
				plan.boundaries.push_back(count());
			}
			try {
				append(row, views);
			} catch (const std::exception &e) {
				throw std::runtime_error(std::format("frame {} draw {}: {}", frame.at("number").dump(), row.at("draw").dump(), e.what()));
			}
		}
		plan.boundaries.push_back(count());
		if (frame.contains("copies")) {
			for (auto &copy : frame.at("copies")) {
				auto &dest = resources.at(number(copy.at("dest")));
				auto &src = resources.at(number(copy.at("source")));
				if (&dest == &src || !dest.bytes || dest.bytes != src.bytes || dest.index.BufferLocation ||
					dest.cbv.BufferLocation || src.cbv.BufferLocation || src.index.BufferLocation || dest.state == D3D12_RESOURCE_STATE_COPY_DEST ||
					dest.state == D3D12_RESOURCE_STATE_COPY_SOURCE || src.state == D3D12_RESOURCE_STATE_COPY_DEST)
					throw std::runtime_error("invalid buffer copy");
				use(dest, D3D12_RESOURCE_STATE_COPY_DEST, plan.finish);
				use(src, D3D12_RESOURCE_STATE_COPY_SOURCE, plan.finish);
				plan.copies.emplace_back(&dest, &src);
			}
		}
		if (plan.screen) {
			use(*plan.screen, D3D12_RESOURCE_STATE_COPY_SOURCE, plan.finish);
			auto desc = plan.screen->object->GetDesc();
			plan.copy_region = {0, 0, 0, min(WIDTH, UINT(desc.Width)), min(HEIGHT, desc.Height), 1};
		}
		for (auto &r : resources) {
			// Buffers decay after ExecuteCommandLists. The screen returns to COMMON after the copy.
			if (r.bytes || &r == plan.screen)
				r.state = D3D12_RESOURCE_STATE_COMMON;
			else
				use(r, D3D12_RESOURCE_STATE_COMMON, plan.finish);
		}
	}

public:
	void load(const char *path, UINT image_limit)
	{
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file || file.tellg() > (64 << 20))
			throw std::runtime_error("missing or oversized scene");
		file.seekg(0);
		const auto scene = json::parse(file);
		const auto &data = scene.at("resources"), &sequence = scene.at("frames"), &views = scene.at("views");
		native = scene.at("version") == 2;
		if ((!native && scene.at("version") != 1) || !data.is_array() || data.size() > 8192 || !views.is_array() ||
			!sequence.is_array() || sequence.empty() || sequence.size() > 60)
			throw std::runtime_error("invalid or unsupported replay scene");
		if (native)
			originals.load(path, scene);
		if (native || scene.contains("shaders")) {
			for (const auto &row : scene.at("shaders")) {
				const UINT id = number(row.at("id"));
				if (!id || shaders.contains(id) || (row.at("format") != "DXIL" && row.at("format") != "DXBC"))
					throw std::runtime_error("invalid shader layout");
				auto &shader = shaders[id];
				shader.dxil = row.at("format") == "DXIL";
				for (const auto &binding : row.at("constants")) {
					UINT reg = number(binding.at(0), 13), size = number(binding.at(1), 65536);
					if (!size || size % 4 || (!shader.constants.empty() && shader.constants.back().first >= reg))
						throw std::runtime_error("invalid constant buffer declaration");
					shader.constants.emplace_back(reg, size);
				}
				for (const auto &binding : row.at("samplers")) {
					UINT reg = number(binding.at(0), 15), mode = number(binding.at(1), 2);
					if (!mode || (!shader.samplers.empty() && shader.samplers.back().first >= reg))
						throw std::runtime_error("invalid sampler declaration");
					shader.samplers.emplace_back(reg, mode);
				}
			}
			if (native || !shaders.empty()) {
				const UINT bytes = native ? 65536 : 4 * 14 * 65536;
				constants.Attach(create_buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
				void *mapped;
				CHECK(constants->Map(0, nullptr, &mapped));
				memset(mapped, 0, bytes);
				constants->Unmap(0, nullptr);
			}
		}
		crc_init();
		CHECK(lists[0]->Reset(frames[0].allocators[0], nullptr));
		D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, UINT(data.size() + 1)};
		CHECK(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtvs)));
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
		heap.NumDescriptors = UINT(2 * data.size() + 1);
		CHECK(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&dsvs)));
		auto rt = rtvs->GetCPUDescriptorHandleForHeapStart();
		auto ds = dsvs->GetCPUDescriptorHandleForHeapStart();
		std::vector<ComPtr<ID3D12Resource>> uploads;
		constexpr UINT64 max_image_bytes = 2ull << 30;
		UINT64 bytes = 0, image_budget = max_image_bytes;
		resources.resize(data.size());
		std::ifstream captured;
		// Synthetic uploads can exhaust the DLL's per-frame mesh snapshot budget.
		for (bool original : {true, false}) {
			for (size_t i = 0; i < data.size(); ++i) {
				const auto &desc = data[i];
				if (desc.value("captured", false) != original)
					continue;
				auto &r = resources[i];
				r.writable = desc.value("uav", false);
				r.captured = original;
				if (original && !captured.is_open())
					captured.open(std::string(path) + ".buf", std::ios::binary);
				if (original || desc.contains("bytes")) {
					bytes += number(desc.at("bytes"));
					if (bytes > (768 << 20))
						throw std::runtime_error("replay buffer budget exceeded");
					buffer(r, desc, uploads, captured);
				} else {
					image(r, desc, rt, ds, uploads, image_limit, image_budget);
				}
			}
		}
		if (captured.is_open() && captured.peek() != EOF)
			throw std::runtime_error("unexpected trailing replay buffer data");
		CHECK(lists[0]->Close());
		queue->ExecuteCommandLists(1, (ID3D12CommandList**)&lists[0]);
		wait_for(signal());
		uploads.clear();

		command_lists[0] = lists[0];
		for (const auto &frame : sequence)
			append_frame(frame, views);
		tables.clear();
		if (native) {
			originals.finish();
			printf("replay: %zu original pipelines\n", originals.count());
		}
		printf("replay: %u frames, %u calls, %zu lists, %zu resources, %zu pipelines, %u descriptors, "
			"%llu MiB of images, %llu MiB of buffer data\n", length(), count(), command_lists.size(),
			resources.size(), pipelines.size() + originals.count(), cursor, (max_image_bytes - image_budget) >> 20, bytes >> 20);
	}

	UINT count() const { return UINT(commands.size()); }
	UINT length() const { return UINT(cycle.size()); }
	ID3D12GraphicsCommandList *first_list(UINT frame) const
	{
		return static_cast<ID3D12GraphicsCommandList*>(cycle[frame % length()].batches.front());
	}

	void record(UINT frame, ID3D12CommandAllocator *allocator, ID3D12Resource *back_buffer) const
	{
		const D3D12_VIEWPORT viewport{0, 0, 64, 64, 0, 1};
		const D3D12_RECT scissor{0, 0, 64, 64};
		const auto &plan = cycle[frame % length()];
		for (UINT i = 0; i < plan.lists(); ++i) {
			auto *list = static_cast<ID3D12GraphicsCommandList*>(plan.batches[i]);
			if (i)
				CHECK(list->Reset(allocator, nullptr));
			if (auto *samplers = originals.sampler_heap()) {
				ID3D12DescriptorHeap *heaps[] = {gpu_heap, samplers};
				list->SetDescriptorHeaps(2, heaps);
			} else if (i) {
				list->SetDescriptorHeaps(1, &gpu_heap);
			}
			list->RSSetViewports(1, &viewport);
			list->RSSetScissorRects(1, &scissor);
			for (UINT j = plan.boundaries[i]; j < plan.boundaries[i + 1]; ++j)
				commands[j].record(list, arguments.Get());
			if (i + 1 == plan.lists()) {
				if (!plan.finish.empty())
					list->ResourceBarrier(UINT(plan.finish.size()), plan.finish.data());
				for (auto [dest, src] : plan.copies)
					list->CopyBufferRegion(dest->object.Get(), 0, src->object.Get(), 0, dest->bytes);
				if (auto *screen = plan.screen) {
					transition(list, back_buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
					D3D12_TEXTURE_COPY_LOCATION dst{back_buffer, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
					D3D12_TEXTURE_COPY_LOCATION src{screen->object.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
					list->CopyTextureRegion(&dst, 0, 0, 0, &src, &plan.copy_region);
					transition(list, screen->object.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
					transition(list, back_buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
				}
			}
			CHECK(list->Close());
		}
	}

	void submit(UINT frame) const
	{
		const auto &plan = cycle[frame % length()];
		queue->ExecuteCommandLists(plan.lists(), plan.batches.data());
	}
};
}
