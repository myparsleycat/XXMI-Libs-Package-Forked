#include "UploadHashGpu.h"

#include <cstring>
#include <utility>

#include "UploadHashShader.h"
#include "crc32c.h"

namespace {
using Shift = uint32_t[4][256];

uint32_t apply_shift(const Shift &table, uint32_t crc)
{
	return table[0][crc & 255] ^ table[1][(crc >> 8) & 255] ^ table[2][(crc >> 16) & 255] ^ table[3][crc >> 24];
}

// Linear CRC32C shifts by 4 bytes, then by 16, 32, ... 2048 bytes.
struct CrcShifts {
	Shift levels[9];

	CrcShifts()
	{
		for (UINT byte = 0; byte < 4; ++byte) {
			for (UINT i = 0; i < 256; ++i) {
				uint32_t crc = i << (byte * 8);
				for (UINT bit = 0; bit < 32; ++bit)
					crc = (crc >> 1) ^ ((0u - (crc & 1)) & 0x82f63b78u);
				levels[0][byte][i] = crc;
			}
		}
		for (UINT level = 1; level < ARRAYSIZE(levels); ++level) {
			const Shift &previous = levels[level - 1];
			for (UINT byte = 0; byte < 4; ++byte) {
				for (UINT i = 0; i < 256; ++i) {
					uint32_t crc = apply_shift(previous, previous[byte][i]);
					if (level == 1)
						crc = apply_shift(previous, apply_shift(previous, crc));
					levels[level][byte][i] = crc;
				}
			}
		}
	}
};

const CrcShifts &shifts()
{
	static const CrcShifts tables;
	return tables;
}

bool create_buffer(ID3D12Device *device, UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags,
	D3D12_RESOURCE_STATES state, ID3D12Resource **resource)
{
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = type;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = size;
	desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	desc.Flags = flags;
	return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
		IID_PPV_ARGS(resource)));
}
}

bool Dx12UploadHashPipeline::initialize(ID3D12Device *device)
{
	if (device->GetNodeCount() != 1 || FAILED(device->CreateRootSignature(0, upload_hash_shader,
			sizeof(upload_hash_shader), IID_PPV_ARGS(&root))))
		return false;

	D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
	desc.pRootSignature = root.Get();
	desc.CS = { upload_hash_shader, sizeof(upload_hash_shader) };
	if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline))))
		return false;

	const auto &lookup = shifts().levels;
	const size_t gpu_bytes = sizeof(lookup) - sizeof(Shift);
	if (!create_buffer(device, gpu_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE,
			D3D12_RESOURCE_STATE_GENERIC_READ, &table_upload)
	    || !create_buffer(device, gpu_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE,
			D3D12_RESOURCE_STATE_COMMON, &tables)
	    || !create_buffer(device, sizeof(UINT) * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION,
			D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &partials))
		return false;
	D3D12_RANGE no_reads = {};
	void *data;
	if (FAILED(table_upload->Map(0, &no_reads, &data)))
		return false;
	memcpy(data, lookup, gpu_bytes);
	table_upload->Unmap(0, nullptr);
	return true;
}

void CALLBACK Dx12UploadHashGpu::start(PTP_CALLBACK_INSTANCE instance, void *context)
{
	auto *gpu = static_cast<Dx12UploadHashGpu*>(context);
	FreeLibraryWhenCallbackReturns(instance, gpu->init_module);
	bool ok;
	{
		Microsoft::WRL::ComPtr<IDXGIFactory1> base;
		Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
		Dx12UploadHashPipeline candidate;
		ok = SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&base))) && SUCCEEDED(base.As(&factory))
			&& Dx12IsHardwareAdapter(factory.Get(), gpu->init_device->GetAdapterLuid())
			&& candidate.initialize(gpu->init_device.Get());
		if (ok)
			gpu->pipeline = std::move(candidate);
	}
	gpu->init_device.Reset();
	gpu->state.store(ok ? State::Ready : State::Failed);
}

const Dx12UploadHashPipeline *Dx12UploadHashGpu::ready(ID3D12Device *device)
{
	State current = state.load();
	if (current != State::Unused)
		return current == State::Ready ? &pipeline : nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&start), &init_module)) {
		state.store(State::Failed);
		return nullptr;
	}
	init_device = device;
	state.store(State::Starting);
	if (!TrySubmitThreadpoolCallback(start, this, nullptr)) {
		FreeLibrary(init_module);
		init_device.Reset();
		state.store(State::Failed);
	}
	return nullptr;
}

UINT64 Dx12UploadHashPipeline::readback_size(UINT64 bytes)
{
	return (bytes / BLOCK_BYTES) * sizeof(UINT) + bytes % BLOCK_BYTES;
}

void Dx12UploadHashPipeline::upload_tables(ID3D12GraphicsCommandList *list) const
{
	list->CopyResource(tables.Get(), table_upload.Get());
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = tables.Get();
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	list->ResourceBarrier(1, &barrier);
}

void Dx12UploadHashPipeline::record(ID3D12GraphicsCommandList *list, ID3D12Resource *source, UINT64 offset, UINT64 bytes,
	ID3D12Resource *readback, UINT64 at) const
{
	UINT blocks = static_cast<UINT>(bytes / BLOCK_BYTES);
	UINT partial_bytes = blocks * sizeof(UINT);
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = partials.Get();
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	list->ResourceBarrier(1, &barrier);
	list->SetComputeRootSignature(root.Get());
	list->SetPipelineState(pipeline.Get());
	list->SetComputeRootShaderResourceView(0, source->GetGPUVirtualAddress() + offset);
	list->SetComputeRootShaderResourceView(1, tables->GetGPUVirtualAddress());
	list->SetComputeRootUnorderedAccessView(2, partials->GetGPUVirtualAddress());
	list->Dispatch(blocks, 1, 1);

	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
	list->ResourceBarrier(1, &barrier);
	list->CopyBufferRegion(readback, at, partials.Get(), 0, partial_bytes);
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
	list->ResourceBarrier(1, &barrier);

	UINT tail = bytes % BLOCK_BYTES;
	if (tail)
		list->CopyBufferRegion(readback, at + partial_bytes, source, offset + bytes - tail, tail);
}

uint32_t Dx12UploadHashPipeline::finish(const BYTE *data, UINT64 bytes, uint32_t seed)
{
	const Shift &shift = shifts().levels[8];
	const UINT *blocks = reinterpret_cast<const UINT*>(data);
	UINT count = static_cast<UINT>(bytes / BLOCK_BYTES);
	uint32_t raw = ~seed;
	for (UINT i = 0; i < count; ++i)
		raw = apply_shift(shift, raw) ^ blocks[i];
	return crc32c_append(~raw, data + count * sizeof(UINT), bytes % BLOCK_BYTES);
}
