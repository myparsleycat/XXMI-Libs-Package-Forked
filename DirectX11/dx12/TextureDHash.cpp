#include "TextureDHash.h"
#include "Bridge.h"
#include "DrawPath.h"
#include "ShimObjects.h"
#include "ResourceTracker.h"
#include "DHash64Dx12.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <DirectXTex.h>

using Microsoft::WRL::ComPtr;

struct Dx12DHashResult {
	ComPtr<ID3D12Resource> readback;
	UINT64 fence = 0;
	UINT64 requested = 0;
	UINT64 completed = 0;
	UINT64 requested_upload = 0, completed_upload = 0;
	UINT64 value = 0;
	UINT sampled_mip = 0, completed_mip = 0;
	bool supported = false;
};

struct Dx12TextureDHashCache {
	std::map<std::tuple<DXGI_FORMAT, UINT, UINT, UINT>, std::shared_ptr<Dx12DHashResult>> views;
};

namespace {
struct Pipeline {
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12PipelineState> state;
	ID3D12Device *owner = nullptr;

	bool ready(ID3D12Device *device) {
		if (owner == device)
			return state != nullptr;
		root.Reset();
		state.Reset();
		owner = device;
		if (FAILED(device->CreateRootSignature(0, dhash_dx12, sizeof(dhash_dx12), IID_PPV_ARGS(&root))))
			return false;
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = root.Get();
		desc.CS = { dhash_dx12, sizeof(dhash_dx12) };
		return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&state)));
	}
};

bool buffer(ID3D12Device *device, bool output, ComPtr<ID3D12Resource> &resource)
{
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = output ? D3D12_HEAP_TYPE_DEFAULT : D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = sizeof(uint64_t);
	desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	desc.Flags = output ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
	return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
		output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(&resource)));
}

bool record(Dx12DHashResult &result, ID3D12Resource *source, DXGI_FORMAT format, UINT mip, UINT mapping,
	D3D12_RESOURCE_STATES before)
{
	static Pipeline pipeline;
	auto *device = dx12_shim->device;
	if (!pipeline.ready(device))
		return false;
	ComPtr<ID3D12Resource> output, readback;
	if (!buffer(device, true, output) || !buffer(device, false, readback) || !Dx12ShimReadGameResource(source))
		return false;

	D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
	auto cpu = Dx12ShimAllocViews(1, &gpu);
	if (!cpu.ptr)
		return false;
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = format;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = mapping;
	srv.Texture2D.MostDetailedMip = mip;
	srv.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(source, &srv, cpu);

	auto *list = Dx12ShimList();
	D3D12_RESOURCE_BARRIER change{};
	change.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	change.Transition = {source, mip, before, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
	bool transition = !(before & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	if (transition)
		list->ResourceBarrier(1, &change);
	Dx12ShimBindHeaps();
	Dx12ShimSetComputeRootSignature(pipeline.root.Get());
	Dx12ShimSetPipelineState(pipeline.state.Get());
	list->SetComputeRootDescriptorTable(0, gpu);
	list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
	list->Dispatch(1, 1, 1);
	if (transition) {
		std::swap(change.Transition.StateBefore, change.Transition.StateAfter);
		list->ResourceBarrier(1, &change);
	}
	change.Transition = {output.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
	list->ResourceBarrier(1, &change);
	list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, sizeof(uint64_t));
	Dx12ShimDeferRelease(source);
	Dx12ShimDeferRelease(output.Get());
	Dx12ShimDeferRelease(readback.Get());
	result.readback = std::move(readback);
	result.fence = Dx12ShimPendingFence();
	return true;
}
}

bool Dx12GetTextureDHash(ID3D11Resource *resource, ID3D11View *view, UINT preferred, bool rehash,
	uint64_t &hash, bool &pending)
{
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D || !dx12_shim)
		return false;
	auto *texture = static_cast<ShimTexture2D*>(resource);
	if (!texture->dhash_source)
		return false;
	DXGI_FORMAT format = texture->mDesc.Format;
	UINT first = 0, count = texture->mDesc.MipLevels;
	UINT mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	ComPtr<ID3D11ShaderResourceView> srv;
	if (view && SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&srv)))) {
		D3D11_SHADER_RESOURCE_VIEW_DESC desc;
		srv->GetDesc(&desc);
		if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
			return false;
		mapping = static_cast<ShimShaderResourceView*>(srv.Get())->dhash_component_mapping;
		format = desc.Format;
		first = desc.Texture2D.MostDetailedMip;
		count = desc.Texture2D.MipLevels;
	}
	if (!texture->dhash_cache)
		texture->dhash_cache = std::make_shared<Dx12TextureDHashCache>();
	auto &entry = texture->dhash_cache->views[{format, first, count, mapping}];
	if (!entry) {
		entry = std::make_shared<Dx12DHashResult>();
		auto type = DirectX::FormatDataType(format);
		D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
		entry->supported = mapping && (type == DirectX::FORMAT_TYPE_UNORM || type == DirectX::FORMAT_TYPE_SNORM || type == DirectX::FORMAT_TYPE_FLOAT)
			&& !DirectX::IsDepthStencil(format) && !DirectX::IsPlanar(format, true)
			&& SUCCEEDED(dx12_shim->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
			&& (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);
	}
	if (!entry->supported)
		return false;
	auto &result = *entry;
	if (result.fence && Dx12ShimFenceReached(result.fence)) {
		void *mapped;
		UINT mip;
		UINT64 generation;
		LONG state;
		if (!Dx12ShimSubmissionDiscarded(result.fence) && Dx12ShimFence(nullptr)->GetCompletedValue() != UINT64_MAX
		    && Dx12DHashMip(texture->dhash_source, texture->dhash_serial, 0, 0, result.sampled_mip, 1, &mip, &generation, &state)
		    && generation == result.requested && SUCCEEDED(result.readback->Map(0, nullptr, &mapped))) {
			memcpy(&result.value, mapped, sizeof(hash));
			D3D12_RANGE no_writes{};
			result.readback->Unmap(0, &no_writes);
			result.completed = result.requested;
			result.completed_upload = result.requested_upload;
			result.completed_mip = result.sampled_mip;
		}
		result.fence = 0;
		result.readback.Reset();
	}
	if (result.completed) {
		UINT mip;
		UINT64 generation, invalidated;
		LONG state;
		if (!Dx12DHashMip(texture->dhash_source, texture->dhash_serial, 0, 0, result.completed_mip, 1,
			&mip, &generation, &state, &invalidated) || invalidated > result.completed) {
			result.completed = result.completed_upload = 0;
			result.value = 0;
		}
	}
	hash = result.value;
	auto *list = Dx12DHashCommandList();
	if (list && !result.fence && (!result.completed || rehash)) {
		UINT mip;
		UINT64 generation;
		LONG state;
		if (Dx12DHashMip(texture->dhash_source, texture->dhash_serial, preferred, result.completed_upload,
			first, count, &mip, &generation, &state) && generation != result.completed && state != DX12_STATE_UNKNOWN) {
			auto &requests = list->mDHashRequests;
			if (std::none_of(requests.begin(), requests.end(), [&](const auto &r) { return r.result.lock() == entry; }))
				requests.push_back({entry, texture->dhash_source, texture->dhash_serial, format, first, count, preferred, mapping, rehash, texture->dhash_placed});
		}
	}
	pending |= !result.completed && result.fence;
	return result.completed != 0;
}

void Dx12SubmitTextureDHashes(ID3D12CommandQueue *queue, const std::vector<Dx12DHashRequest> &requests)
{
	if (requests.empty())
		return;
	bool recorded = false;
	if (dx12_shim && queue == dx12_shim->queue) {
		for (const auto &r : requests) {
			auto result = r.result.lock();
			if (!result || result->fence || (result->completed && !r.rehash))
				continue;
			UINT mip;
			UINT64 generation, upload_version;
			LONG state;
			if (Dx12DHashMip(r.source.Get(), r.serial, r.preferred, result->completed_upload, r.first, r.count,
				&mip, &generation, &state, nullptr, &upload_version) && generation != result->completed && state != DX12_STATE_UNKNOWN
			    && record(*result, r.source.Get(), r.format, mip, r.mapping, static_cast<D3D12_RESOURCE_STATES>(state))) {
				result->requested = generation;
				result->requested_upload = upload_version;
				result->sampled_mip = mip;
				recorded = true;
			}
		}
	}
	if (recorded)
		Dx12ShimSubmit();
}
