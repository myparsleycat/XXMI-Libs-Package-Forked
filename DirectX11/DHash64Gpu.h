#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>
#include <span>

#include "TextureFingerprint.h"

class DHash64Gpu final
{
public:
    struct Job {
        ID3D11Texture2D *texture;
        ID3D11ShaderResourceView *view;
        DXGI_FORMAT format;
        UINT mip;
        TextureHash *result;
        HRESULT status;
    };

    HRESULT Compute(ID3D11DeviceContext *context, std::span<Job> jobs);

private:
    HRESULT Prepare(ID3D11Device *device, bool fingerprint, UINT count);

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shaders[2];
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
    Microsoft::WRL::ComPtr<ID3D11Buffer> output, staging;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> views[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];
};
