#pragma once

#include "../TextureFingerprint.h"
#include <d3d11.h>
#include <cstdint>
#include <memory>
#include <vector>
#include <d3d12.h>
#include <wrl/client.h>

struct Dx12DHashResult;
struct Dx12HashCapture {
	std::shared_ptr<Dx12DHashResult> result;
	const char *failure = "unsupported_view";
};
bool Dx12GetTextureDHash(TextureHashQuery &query, UINT preferred, bool rehash, Dx12HashCapture *capture = nullptr);
std::string Dx12CaptureHashField(Dx12DHashResult &result, bool &pending);

struct Dx12DHashBarrier {
	ID3D12Heap *heap = nullptr;
	bool enhanced = false;
};

struct Dx12DHashRequest {
	std::weak_ptr<Dx12DHashResult> result;
	Microsoft::WRL::ComPtr<ID3D12Resource> source;
	UINT64 serial;
	DXGI_FORMAT format;
	UINT first, count, preferred, mapping, short_side;
	bool rehash, placed, fingerprint;
	std::weak_ptr<Dx12DHashResult> capture;
	UINT later_mip = UINT_MAX;

	void cancel(const char *reason) const;
	bool cancelBarrier(Dx12DHashBarrier barrier) const;
};

void Dx12DHashWrite(std::vector<Dx12DHashRequest> &requests, ID3D12Resource *resource, UINT mip);
void Dx12SubmitTextureDHashes(ID3D12CommandQueue *queue, const std::vector<Dx12DHashRequest> &requests);
