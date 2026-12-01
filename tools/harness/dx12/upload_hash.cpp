#include "DirectX11/dx12/UploadHashGpu.h"
#include "crc32c.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static void check(HRESULT hr)
{
	if (FAILED(hr)) {
		fprintf(stderr, "D3D12 upload hash check failed (HRESULT %08lx)\n", hr);
		exit(1);
	}
}

static ComPtr<ID3D12Resource> buffer(ID3D12Device *device, size_t bytes, D3D12_HEAP_TYPE type,
	D3D12_RESOURCE_STATES state)
{
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = type;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = bytes;
	desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ComPtr<ID3D12Resource> resource;
	check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&resource)));
	return resource;
}

int main()
{
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter> warp;
	ComPtr<ID3D12Device> device;
	check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
	check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
	check(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));

	Dx12UploadHashPipeline pipeline;
	if (!pipeline.initialize(device.Get())) {
		fputs("Could not initialize the CRC pipeline on WARP\n", stderr);
		return 1;
	}
	const UINT offset = 32, bytes = (4u << 20) + 37;
	std::vector<BYTE> input(offset + bytes);
	UINT value = 123456789;
	for (BYTE &byte : input) {
		value = value * 1664525u + 1013904223u;
		byte = static_cast<BYTE>(value >> 24);
	}
	auto upload = buffer(device.Get(), input.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
	const UINT readback_offset = 256;
	auto readback = buffer(device.Get(), readback_offset + pipeline.readback_size(bytes), D3D12_HEAP_TYPE_READBACK,
		D3D12_RESOURCE_STATE_COPY_DEST);
	void *mapped;
	D3D12_RANGE empty = {};
	check(upload->Map(0, &empty, &mapped));
	memcpy(mapped, input.data(), input.size());
	upload->Unmap(0, nullptr);

	D3D12_COMMAND_QUEUE_DESC desc = {};
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12CommandAllocator> allocator;
	ComPtr<ID3D12GraphicsCommandList> list;
	ComPtr<ID3D12Fence> fence;
	check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
	check(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)));
	check(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
	check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
	pipeline.upload_tables(list.Get());
	pipeline.record(list.Get(), upload.Get(), offset, bytes, readback.Get(), readback_offset);
	check(list->Close());
	ID3D12CommandList *lists[] = { list.Get() };
	queue->ExecuteCommandLists(1, lists);
	check(queue->Signal(fence.Get(), 1));
	check(fence->SetEventOnCompletion(1, nullptr));
	check(device->GetDeviceRemovedReason());

	check(readback->Map(0, nullptr, &mapped));
	uint32_t seed = crc32c_append(0, input.data(), offset);
	uint32_t actual = pipeline.finish(static_cast<BYTE*>(mapped) + readback_offset, bytes, seed);
	readback->Unmap(0, &empty);
	uint32_t expected = crc32c_append(0, input.data(), input.size());
	if (actual != expected) {
		fprintf(stderr, "Compute CRC32C %08x differs from CPU CRC32C %08x\n", actual, expected);
		return 1;
	}

	Dx12UploadHashGpu automatic;
	automatic.ready(device.Get());
	while (automatic.starting())
		Sleep(1);
	if (automatic.ready(device.Get())) {
		fputs("Automatic upload hashing selected compute on WARP\n", stderr);
		return 1;
	}
	printf("Upload hash OK (CRC32C %08x, CPU fallback on WARP)\n", actual);
	return 0;
}
