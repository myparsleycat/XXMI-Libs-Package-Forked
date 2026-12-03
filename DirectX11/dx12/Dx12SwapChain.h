#pragma once

#include <vector>
#include <wrl/client.h>

#include "Dx12Common.h"

class Dx12CommandQueue;

class Dx12SwapChain final : public IDXGISwapChain4
{
public:
	static const GUID ProxyIID;
	static void *sVtbl;

	IDXGISwapChain4 *mOrig;
	// Highest N of the IDXGISwapChainN the original implements
	int mVersion;
	volatile LONG mRef;

	// The creation queue anchors the swap chain's device queries.
	Dx12CommandQueue *mQueue;
	const bool mHardwareAdapter;

	Dx12SwapChain(Dx12CommandQueue *queue, IDXGISwapChain *orig);

	bool Supports(REFIID riid);
	// Borrowed with the shim lock held.
	ID3D12CommandQueue *PresentQueue(UINT buffer_index) const;
	bool Resizing() const { return mResizing; }

#include "generated/Dx12SwapChain.decl.inl"

private:
	std::vector<Microsoft::WRL::ComPtr<ID3D12CommandQueue>> mPresentQueues;
	bool mPresentQueuesKnown = true;
	bool mResizing = false;

	void CountQueues(int change);
	HRESULT BeginResize();
	void FinishResize(HRESULT hr, std::vector<Microsoft::WRL::ComPtr<ID3D12CommandQueue>> queues,
			bool queues_known);
};

// Replaces a swap chain DXGI just created on the original of queue with its
// proxy.
void Dx12WrapSwapChain(Dx12CommandQueue *queue, IDXGISwapChain **ppSwapChain);

// When swap chains of device presented on queue and all of them are gone, the
// queue of the swap chain made last, if that one is alive, with a reference.
// An address counts until a queue is made at it again, so queue may have been
// destroyed since.
ID3D12CommandQueue *Dx12SwapChainQueueReplacing(ID3D12Device *device, ID3D12CommandQueue *queue);
void Dx12SwapChainQueueMade(ID3D12CommandQueue *queue);
