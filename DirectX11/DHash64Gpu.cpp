#include <Windows.h>
#include "DHash64Dx11.h"

#include "FingerprintDx11.h"
#include "DHash64Gpu.h"

using Microsoft::WRL::ComPtr;

static constexpr UINT stride = sizeof(TextureFingerprint);

HRESULT DHash64Gpu::Prepare(ID3D11Device *device, bool fingerprint, UINT count)
{
    HRESULT hr;
    auto &shader = shaders[fingerprint];
    if (!shader) {
        const auto *code = fingerprint ? fingerprint_dx11 : dhash_dx11;
        size_t size = fingerprint ? sizeof(fingerprint_dx11) : sizeof(dhash_dx11);
        hr = device->CreateComputeShader(code, size, nullptr, &shader);
        if (FAILED(hr)) return hr;
    }
    if (!sampler) {
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        hr = device->CreateSamplerState(&desc, &sampler);
        if (FAILED(hr)) return hr;
    }
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = stride * ARRAYSIZE(views);
    buffer.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    buffer.StructureByteStride = sizeof(uint32_t);
    if (!output) {
        buffer.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        hr = device->CreateBuffer(&buffer, nullptr, &output);
        if (FAILED(hr)) return hr;
    }
    if (!staging) {
        buffer.BindFlags = 0;
        buffer.Usage = D3D11_USAGE_STAGING;
        buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = device->CreateBuffer(&buffer, nullptr, &staging);
        if (FAILED(hr)) return hr;
    }
    for (UINT i = 0; i < count; ++i) {
        if (views[i]) continue;
        D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
        desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        desc.Buffer.NumElements = stride / sizeof(uint32_t);
        desc.Buffer.FirstElement = i * desc.Buffer.NumElements;
        hr = device->CreateUnorderedAccessView(output.Get(), &desc, &views[i]);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

namespace
{
    class ScopedPredication
    {
    public:
        explicit ScopedPredication(ID3D11DeviceContext* context) : context(context)
        {
            context->GetPredication(predicate.GetAddressOf(), &value);
            if (predicate)
                context->SetPredication(nullptr, value);
        }

        ~ScopedPredication()
        {
            if (predicate)
                context->SetPredication(predicate.Get(), value);
        }

    private:
        ID3D11DeviceContext* context;
        ComPtr<ID3D11Predicate> predicate;
        BOOL value = FALSE;
    };

    class ScopedCSState
    {
    public:
        explicit ScopedCSState(ID3D11DeviceContext* context)
            : mOrigContext1(context)
        {
            mNumInterfaces = D3D11_SHADER_MAX_INTERFACES;

            mOrigContext1->CSGetShader(&mComputeShader, mInterfaces, &mNumInterfaces);

            mOrigContext1->CSGetShaderResources(0, 1, &mOrigSRV);
            mOrigContext1->CSGetSamplers(0, 1, &mOrigSampler);
            mOrigContext1->CSGetUnorderedAccessViews(0, 1, &mOrigUAV);
        }

        ~ScopedCSState()
        {
            mOrigContext1->CSSetShader(mComputeShader, mInterfaces, mNumInterfaces);
            mOrigContext1->CSSetShaderResources(0, 1, &mOrigSRV);
            mOrigContext1->CSSetSamplers(0, 1, &mOrigSampler);
            mOrigContext1->CSSetUnorderedAccessViews(0, 1, &mOrigUAV, nullptr);

            SafeRelease(mComputeShader);
            SafeRelease(mOrigSRV);
            SafeRelease(mOrigSampler);
            SafeRelease(mOrigUAV);

            // Only the first mNumInterfaces entries were written by CSGetShader:
            for (UINT i = 0; i < mNumInterfaces; i++)
                SafeRelease(mInterfaces[i]);
        }

        ScopedCSState(const ScopedCSState&) = delete;
        ScopedCSState& operator=(const ScopedCSState&) = delete;

    private:
        template<typename T>
        static void SafeRelease(T*& ptr)
        {
            if (ptr)
            {
                ptr->Release();
                ptr = nullptr;
            }
        }

        ID3D11DeviceContext* mOrigContext1;

        ID3D11ComputeShader* mComputeShader = nullptr;

        ID3D11ClassInstance* mInterfaces[D3D11_SHADER_MAX_INTERFACES];

        UINT mNumInterfaces = 0;

        ID3D11ShaderResourceView* mOrigSRV = nullptr;
        ID3D11SamplerState* mOrigSampler = nullptr;
        ID3D11UnorderedAccessView* mOrigUAV = nullptr;
    };
}

HRESULT DHash64Gpu::Compute(ID3D11DeviceContext *context, std::span<Job> jobs)
{
    if (jobs.empty() || jobs.size() > ARRAYSIZE(views))
        return E_INVALIDARG;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    bool fingerprint = jobs.front().result->is_fingerprint();
    HRESULT hr = Prepare(device.Get(), fingerprint, UINT(jobs.size()));
    if (FAILED(hr)) return hr;

    ScopedPredication predication(context);
    UINT bytes = 0;
    {
        ScopedCSState savedState(context);
        context->CSSetShader(shaders[fingerprint].Get(), nullptr, 0);
        context->CSSetSamplers(0, 1, sampler.GetAddressOf());
        for (UINT i = 0; i < jobs.size(); ++i) {
            auto &job = jobs[i];
            if (fingerprint && TextureFingerprint::requires_format(job.format)) {
                UINT flags = 0;
                job.status = device->CheckFormatSupport(job.format, &flags);
                if (FAILED(job.status)) continue;
                if (!(flags & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
                    job.status = DXGI_ERROR_UNSUPPORTED;
                    continue;
                }
            }
            ComPtr<ID3D11ShaderResourceView> alternate;
            auto *srv = job.view;
            if (!srv) {
                D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
                desc.Format = job.format;
                desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                desc.Texture2D.MostDetailedMip = job.mip;
                desc.Texture2D.MipLevels = 1;
                job.status = device->CreateShaderResourceView(job.texture, &desc, &alternate);
                if (FAILED(job.status)) continue;
                srv = alternate.Get();
            }
            context->CSSetShaderResources(0, 1, &srv);
            ComPtr<ID3D11ShaderResourceView> bound;
            context->CSGetShaderResources(0, 1, &bound);
            // An overlapping output binding causes the runtime to clear the SRV slot.
            if (bound.Get() != srv) {
                job.status = E_PENDING;
                continue;
            }
            context->CSSetUnorderedAccessViews(0, 1, views[i].GetAddressOf(), nullptr);
            context->Dispatch(1, 1, 1);
            job.status = S_OK;
            bytes = i * stride + UINT(job.result->size());
        }
    }
    if (!bytes) return S_OK;
    D3D11_BOX box{0, 0, 0, bytes, 1, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, output.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return hr;
    for (size_t i = 0; i < jobs.size(); ++i)
        if (SUCCEEDED(jobs[i].status))
            jobs[i].result->read(static_cast<const BYTE*>(mapped.pData) + i * stride);
    context->Unmap(staging.Get(), 0);
    return S_OK;
}
