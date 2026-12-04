// Built as RTSSHooks64.dll by build.bat: skin.exe queuegone rtss calls
// D3D11On12CreateDevice through it, so that d3d11.dll sees the module RTSS
// draws its overlay from as the caller.
#include <d3d11on12.h>

extern "C" __declspec(dllexport) HRESULT create_on12(PFN_D3D11ON12_CREATE_DEVICE create, IUnknown *device, UINT flags,
	const D3D_FEATURE_LEVEL *levels, UINT level_count, IUnknown *const *queues, UINT queue_count, UINT node_mask,
	ID3D11Device **on12, ID3D11DeviceContext **context, D3D_FEATURE_LEVEL *chosen)
{
	return create(device, flags, levels, level_count, queues, queue_count, node_mask, on12, context, chosen);
}
