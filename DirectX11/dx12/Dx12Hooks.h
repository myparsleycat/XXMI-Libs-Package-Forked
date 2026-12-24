#pragma once

#include <d3d11.h>
#include <d3d11on12.h>

// Loader calls only process pending exports. DXGI factory creation also
// checks whether an existing hook was restored to its original code.
void Dx12HookExports(bool refresh = false);
void Dx12LogStartup(bool wrapped_queue);

// D3D11On12CreateDevice for a caller that may be holding our proxies of the
// D3D12 device and queues: the D3D11 runtime needs the originals.
HRESULT Dx12D3D11On12CreateDevice(PFN_D3D11ON12_CREATE_DEVICE orig, bool rtss_queue_recovery, IUnknown *pDevice, UINT Flags,
		const D3D_FEATURE_LEVEL *pFeatureLevels, UINT FeatureLevels, IUnknown *const *ppCommandQueues,
		UINT NumQueues, UINT NodeMask, ID3D11Device **ppDevice, ID3D11DeviceContext **ppImmediateContext,
		D3D_FEATURE_LEVEL *pChosenFeatureLevel);
