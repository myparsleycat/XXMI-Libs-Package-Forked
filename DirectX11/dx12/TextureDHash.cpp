#include "TextureDHash.h"
#include "../TextureDHash.h"
#include "Bridge.h"
#include "DrawPath.h"
#include "Dx12CommandQueue.h"
#include "ShimObjects.h"
#include "ResourceTracker.h"
#include "DHash64Dx12.h"
#include "FingerprintDx12.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <DirectXTex.h>

using Microsoft::WRL::ComPtr;

struct Dx12DHashResult {
	ID3D12Resource *source = nullptr;
	UINT64 serial = 0;
	ComPtr<ID3D12Resource> readback;
	SIZE_T offset = 0;
	size_t request_index = 0;
	UINT64 fence = 0;
	UINT64 requested = 0;
	UINT64 completed = 0;
	UINT64 requested_upload = 0, completed_upload = 0;
	TextureHash value;
	UINT sampled_mip = 0, completed_mip = 0;
	bool supported = false;
	const char *failure = "not_submitted";

	void snapshot(const Dx12DHashResult &cached)
	{
		*this = cached;
		// During a rehash the cache can still serve its previous value.
		if (fence)
			completed = 0;
	}
};

void Dx12DHashRequest::cancel(const char *reason) const
{
	if (auto pending = capture.lock())
		pending->failure = reason;
}

static bool affects_selection(UINT written, UINT selected, UINT first, UINT short_side, UINT preferred)
{
	// Preferred levels compete coarsest first. Fallback levels compete finest first.
	if (preferred && IsPreferredDHashMip(selected, first, short_side, preferred))
		return written >= selected && IsPreferredDHashMip(written, first, short_side, preferred);
	return written <= selected;
}

void Dx12DHashWrite(std::vector<Dx12DHashRequest> &requests, ID3D12Resource *resource, UINT mip)
{
	auto keep = requests.begin();
	for (auto it = keep; it != requests.end(); ++it) {
		auto &r = *it;
		if (r.source.Get() == resource) {
			if (mip == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || (r.count == 1 && mip == r.first)) {
				r.cancel("write_after_draw");
				continue;
			}
			// Earlier lists may still initialize mips. Keep the highest-priority later write until submission.
			if (mip >= r.first && mip - r.first < r.count &&
			    (r.later_mip == UINT_MAX || affects_selection(mip, r.later_mip, r.first, r.short_side, r.preferred)))
				r.later_mip = mip;
		}
		if (keep != it)
			*keep = std::move(r);
		++keep;
	}
	requests.erase(keep, requests.end());
}

bool Dx12DHashRequest::cancelBarrier(Dx12DHashBarrier barrier) const
{
	if (!placed)
		return false;
	if (barrier.heap) {
		Dx12ResourceInfo info;
		if (Dx12GetResourceInfo(source.Get(), &info) && info.serial == serial &&
		    info.placement && info.placement != barrier.heap)
			return false;
	}
	cancel(barrier.enhanced ? "enhanced_barrier" : "alias_barrier");
	return true;
}

struct Dx12TextureDHashCache {
	std::map<std::tuple<DXGI_FORMAT, UINT, UINT, UINT, UINT, bool>, std::shared_ptr<Dx12DHashResult>> views;
};

namespace {
struct Pipeline {
	ComPtr<ID3D12RootSignature> root;
	ComPtr<ID3D12PipelineState> state;
	ID3D12Device *owner = nullptr;

	bool ready(ID3D12Device *device, bool fingerprint) {
		if (owner == device)
			return state != nullptr;
		root.Reset();
		state.Reset();
		owner = device;
		const auto *code = fingerprint ? fingerprint_dx12 : dhash_dx12;
		size_t size = fingerprint ? sizeof(fingerprint_dx12) : sizeof(dhash_dx12);
		if (FAILED(device->CreateRootSignature(0, code, size, IID_PPV_ARGS(&root))))
			return false;
		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = root.Get();
		desc.CS = { code, size };
		return SUCCEEDED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&state)));
	}
};

bool buffer(ID3D12Device *device, UINT64 bytes, bool output, ComPtr<ID3D12Resource> &resource)
{
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = output ? D3D12_HEAP_TYPE_DEFAULT : D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = bytes;
	desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	desc.Flags = output ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
	return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
		output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
		IID_PPV_ARGS(&resource)));
}

struct DHashBatch {
	ComPtr<ID3D12Resource> output, readback;
	SIZE_T bytes = 0;
	static constexpr SIZE_T stride(bool fingerprint) {
		return fingerprint ? sizeof(TextureFingerprint) : D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT;
	}

	bool record(Dx12DHashResult &result, const Dx12DHashRequest &request, UINT mip, D3D12_RESOURCE_STATES before);
	void submit();
};

bool DHashBatch::record(Dx12DHashResult &result, const Dx12DHashRequest &request, UINT mip, D3D12_RESOURCE_STATES before)
{
	static Pipeline pipelines[2];
	auto &pipeline = pipelines[request.fingerprint];
	auto *device = dx12_shim->device;
	auto *source = request.source.Get();
	if (!pipeline.ready(device, request.fingerprint) || !Dx12ShimReadGameResource(source))
		return false;

	D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
	auto cpu = Dx12ShimAllocViews(1, &gpu);
	if (!cpu.ptr)
		return false;
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = request.format;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = request.mapping;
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
	list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress() + bytes);
	list->Dispatch(1, 1, 1);
	if (transition) {
		std::swap(change.Transition.StateBefore, change.Transition.StateAfter);
		list->ResourceBarrier(1, &change);
	}
	Dx12ShimDeferRelease(source);
	result.readback = readback;
	result.offset = bytes;
	result.fence = Dx12ShimPendingFence();
	bytes += stride(request.fingerprint);
	return true;
}

void DHashBatch::submit()
{
	auto *list = Dx12ShimList();
	D3D12_RESOURCE_BARRIER change{};
	change.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	change.Transition = {output.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
	list->ResourceBarrier(1, &change);
	list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, bytes);
	Dx12ShimDeferRelease(output.Get());
	Dx12ShimDeferRelease(readback.Get());
	Dx12ShimSubmit();
}
}

static bool Dx12ReadTextureDHash(Dx12DHashResult &result, TextureHash &hash, bool &pending, UINT &sampled_mip);

bool Dx12GetTextureDHash(TextureHashQuery &query, UINT preferred, bool rehash, Dx12HashCapture *capture)
{
	auto *resource = query.resource;
	auto *view = query.view;
	const bool fingerprint = query.hash.is_fingerprint();
	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D || !dx12_shim)
		return false;
	auto *texture = static_cast<ShimTexture2D*>(resource);
	if (!texture->dhash_source) {
		if (capture) capture->failure = "untracked_resource";
		return false;
	}
	auto *list = Dx12ScopeCommandList();
	if (capture && !list)
		capture->failure = "no_command_list";
	if (list && (texture->mDesc.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS)) &&
	    std::ranges::any_of(list->mDHashWrites, [&](const auto &write) { return write.resource == texture->dhash_source; })) {
		if (capture) capture->failure = "output_write";
		return false;
	}
	DXGI_FORMAT format = texture->mDesc.Format;
	UINT first = 0, count = texture->mDesc.MipLevels;
	UINT mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	ComPtr<ID3D11ShaderResourceView> srv;
	if (view && SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&srv)))) {
		const auto *shim = static_cast<ShimShaderResourceView*>(srv.Get());
		const auto &desc = shim->mDesc;
		if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
			return false;
		mapping = shim->dhash_component_mapping;
		format = desc.Format;
		const UINT base = desc.Texture2D.MostDetailedMip;
		const UINT end = base + shim->Texture2DMipCount(count);
		first = (std::max)(base, shim->dhash_min_mip);
		if (first >= end)
			return false;
		count = end - first;
	}
	if (!query.accepts_format(format))
		return false;
	if (!texture->dhash_cache)
		texture->dhash_cache = std::make_shared<Dx12TextureDHashCache>();
	auto &entry = texture->dhash_cache->views[{format, first, count, mapping, preferred, fingerprint}];
	if (!entry) {
		entry = std::make_shared<Dx12DHashResult>();
		entry->source = texture->dhash_source;
		entry->value = query.hash;
		entry->serial = texture->dhash_serial;
		D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
		entry->supported = mapping && (TextureFingerprint::supports_format(format) ||
			(!fingerprint && DirectX::FormatDataType(format) == DirectX::FORMAT_TYPE_SNORM))
			&& SUCCEEDED(dx12_shim->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
			&& (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);
	}
	if (!entry->supported) {
		if (capture && mapping) capture->failure = "unsupported_format";
		return false;
	}
	auto &result = *entry;
	const UINT short_side = (std::min)(texture->mDesc.Width, texture->mDesc.Height);
	// Even a cached view can be overwritten between draws. Resolve captures
	// only after submission has removed requests invalidated by later writes.
	bool known = false;
	if (!capture || !list) {
		known = Dx12ReadTextureDHash(result, query.hash, query.pending, query.sample.mip);
		if (!list && fingerprint)
			return false;
		if (!list || result.fence || (!fingerprint && known && !rehash))
			return known;
		UINT mip;
		UINT64 generation;
		LONG state;
		if (fingerprint) {
			const bool changed = std::ranges::any_of(list->mDHashWrites, [&](const auto &w) {
				if (w.resource != result.source)
					return false;
				if (w.mip == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
					return true;
				if (w.mip < first || w.mip - first >= count)
					return false;
				return !known || affects_selection(w.mip, result.completed_mip, first, short_side, preferred);
			});
			if (!changed) {
				if (!Dx12DHashMip(result.source, result.serial, preferred, 0, first, count, &mip, &generation, &state))
					return false;
				if (known && mip == result.completed_mip && generation == result.completed) {
					query.sample = {result.source, mip, mapping, format};
					return true;
				}
			}
			query.pending = true;
			known = false;
		} else if (!Dx12DHashMip(result.source, result.serial, preferred, result.completed_upload,
			first, count, &mip, &generation, &state) || generation == result.completed || state == DX12_STATE_UNKNOWN)
			return known;
	}
	auto &requests = list->mDHashRequests;
	if (result.request_index >= requests.size() || requests[result.request_index].later_mip != UINT_MAX ||
	    requests[result.request_index].result.lock() != entry) {
		result.request_index = requests.size();
		requests.push_back({entry, result.source, result.serial, format, first, count, preferred, mapping, short_side,
			rehash, texture->dhash_placed, fingerprint});
	}
	if (capture) {
		auto &request = requests[result.request_index];
		auto &snapshot = capture->result;
		snapshot = request.capture.lock();
		if (!snapshot) {
			snapshot = std::make_shared<Dx12DHashResult>();
			snapshot->source = result.source;
			snapshot->serial = result.serial;
			snapshot->value = query.hash;
			request.capture = snapshot;
		}
	}
	return known;
}

static bool Dx12ReadTextureDHash(Dx12DHashResult &result, TextureHash &hash, bool &pending, UINT &sampled_mip)
{
	if (result.fence && Dx12ShimFenceReached(result.fence)) {
		void *mapped;
		D3D12_RANGE range{result.offset, result.offset + result.value.size()};
		UINT mip;
		UINT64 generation;
		LONG state;
		if (!Dx12ShimSubmissionDiscarded(result.fence) && Dx12ShimFence(nullptr)->GetCompletedValue() != UINT64_MAX
		    && Dx12DHashMip(result.source, result.serial, 0, 0, result.sampled_mip, 1, &mip, &generation, &state)
		    && generation == result.requested && SUCCEEDED(result.readback->Map(0, &range, &mapped))) {
			result.value.read(static_cast<const BYTE*>(mapped) + result.offset);
			D3D12_RANGE no_writes{};
			result.readback->Unmap(0, &no_writes);
			result.completed = result.requested;
			result.completed_upload = result.requested_upload;
			result.completed_mip = result.sampled_mip;
		} else
			result.failure = "readback_invalid";
		result.fence = 0;
		result.readback.Reset();
	}
	if (result.completed) {
		UINT mip;
		UINT64 generation, invalidated;
		LONG state;
		if (!Dx12DHashMip(result.source, result.serial, 0, 0, result.completed_mip, 1,
			&mip, &generation, &state, &invalidated) || invalidated > result.completed ||
		    (result.value.is_fingerprint() && generation != result.completed)) {
			result.completed = result.completed_upload = 0;
			result.failure = "mip_invalidated";
		}
	}
	if (result.completed) {
		hash = result.value;
		sampled_mip = result.completed_mip;
	}
	pending = !result.completed && result.fence;
	return result.completed != 0;
}

std::string Dx12CaptureHashField(Dx12DHashResult &result, bool &pending)
{
	TextureHash hash;
	UINT mip;
	if (Dx12ReadTextureDHash(result, hash, pending, mip))
		return hash.log_field(mip);
	return std::string(result.value.is_fingerprint() ? " fp_status=" : " dhash_status=") +
		(pending ? "timeout" : result.failure);
}

void Dx12SubmitTextureDHashes(ID3D12CommandQueue *queue, const std::vector<Dx12DHashRequest> &requests)
{
	ComPtr<ID3D12CommandQueue> previous;
	DHashBatch batch;
	const char *submission_failure = nullptr;
	for (const auto &r : requests) {
		if (submission_failure) {
			r.cancel(submission_failure);
			continue;
		}
		auto result = r.result.lock();
		auto capture = r.capture.lock();
		const bool update_cache = result && !result->fence && (!result->completed || r.rehash || r.fingerprint);
		if (!capture && !update_cache)
			continue;
		UINT mip;
		UINT64 generation, upload_version;
		LONG state;
		const UINT64 after = capture || r.fingerprint ? 0 : result->completed_upload;
		if (!Dx12DHashMip(r.source.Get(), r.serial, r.preferred, after, r.first, r.count,
			&mip, &generation, &state, nullptr, &upload_version, capture ? &capture->failure : nullptr))
			continue;
		// Legacy rehash chooses by upload generation, not just by mip priority.
		if (r.later_mip != UINT_MAX && (after || affects_selection(r.later_mip, mip, r.first, r.short_side, r.preferred))) {
			if (capture) capture->failure = "write_after_draw";
			continue;
		}
		if (state == DX12_STATE_UNKNOWN) {
			if (capture) capture->failure = "unknown_state";
			continue;
		}
		if (capture) {
			if (result && ((result->fence && result->requested == generation && result->sampled_mip == mip) ||
			    (!result->fence && result->completed == generation && result->completed_mip == mip))) {
				capture->snapshot(*result);
				continue;
			}
			if (!update_cache)
				result = capture;
		} else if (generation == result->completed && (!r.fingerprint || mip == result->completed_mip))
			continue;
		if (queue != dx12_shim->queue) {
			// The submission lock keeps the game's next signal or wait behind this read.
			// Do not put the presentation queue behind an unresolved scene wait.
			const auto desc = queue->GetDesc();
			previous = dx12_shim->queue;
			if (desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT || desc.NodeMask > 1 ||
			    Dx12ShimQueueUnordered(queue) || !Dx12QueueCanDrain(queue) || !Dx12ShimSetQueue(queue)) {
				previous.Reset();
				submission_failure = "queue_unavailable";
				r.cancel(submission_failure);
				continue;
			}
		}
		if (!batch.output) {
			UINT64 bytes = 0;
			for (const auto &request : requests)
				bytes += DHashBatch::stride(request.fingerprint);
			if (!buffer(dx12_shim->device, bytes, true, batch.output) || !buffer(dx12_shim->device, bytes, false, batch.readback)) {
				submission_failure = "buffer_failed";
				r.cancel(submission_failure);
				continue;
			}
		}
		if (batch.record(*result, r, mip, static_cast<D3D12_RESOURCE_STATES>(state))) {
			if (r.fingerprint)
				result->completed = 0;
			result->requested = generation;
			result->requested_upload = upload_version;
			result->sampled_mip = mip;
			if (capture && capture != result)
				capture->snapshot(*result);
		} else if (capture)
			capture->failure = "record_failed";
	}
	if (batch.bytes)
		batch.submit();
	if (previous && !Dx12ShimSetQueue(previous.Get()))
		Dx12LogInfo("Could not restore queue %p after texture hashing, retrying at present\n", previous.Get());
}
