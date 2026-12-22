#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static void check(HRESULT hr)
{
	if (FAILED(hr)) {
		fprintf(stderr, "D3D11 failed: %08x\n", unsigned(hr));
		exit(1);
	}
}

int main(int argc, char **argv)
{
	const bool hardware = argc > 1 && !strcmp(argv[1], "--hardware");
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	check(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
		nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));

	D3D11_SAMPLER_DESC sampler_desc = {};
	sampler_desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampler_desc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
	ComPtr<ID3D11SamplerState> sampler;
	check(device->CreateSamplerState(&sampler_desc, &sampler));
	context->CSSetSamplers(0, 1, sampler.GetAddressOf());

	const wchar_t *files[] = {L"../../../DirectX11/DHash64.hlsl", L"../../../DirectX11/Fingerprint.hlsl", L"grids.hlsl"};
	const UINT words[] = {2, 16, 4 * (64 + 256 + 1024)};
	ComPtr<ID3D11ComputeShader> shaders[3];
	ComPtr<ID3D11UnorderedAccessView> outputs[3];
	UINT count = 0;
	for (UINT size : words)
		count += size;
	ComPtr<ID3D11Buffer> output, staging;
	D3D11_BUFFER_DESC desc = {count * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
	check(device->CreateBuffer(&desc, nullptr, &output));
	desc.BindFlags = 0;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	check(device->CreateBuffer(&desc, nullptr, &staging));

	UINT offset = 0;
	for (unsigned i = 0; i < 3; ++i) {
		ComPtr<ID3DBlob> blob, error;
		auto hr = D3DCompileFromFile(files[i], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_5_0",
			D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &error);
		if (error)
			fprintf(stderr, "%s\n", static_cast<char*>(error->GetBufferPointer()));
		check(hr);
		check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shaders[i]));
		D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
		uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uav.Buffer = {offset, words[i], 0};
		check(device->CreateUnorderedAccessView(output.Get(), &uav, &outputs[i]));
		offset += words[i];
	}

	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
	UINT header[2];
	std::vector<BYTE> bytes(256 * 256);
	while (fread(header, sizeof(header), 1, stdin) == 1) {
		auto format = DXGI_FORMAT(header[0]);
		UINT side = header[1];
		if ((format != DXGI_FORMAT_BC5_UNORM && format != DXGI_FORMAT_BC7_UNORM && format != DXGI_FORMAT_BC7_UNORM_SRGB)
			|| side < 4 || side > 256 || side % 4 || fread(bytes.data(), 1, side * side, stdin) != side * side)
			return 1;
		D3D11_TEXTURE2D_DESC tex = {side, side, 1, 1, format, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
		D3D11_SUBRESOURCE_DATA src = {bytes.data(), side * 4, side * side};
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> srv;
		check(device->CreateTexture2D(&tex, &src, &texture));
		check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
		context->CSSetShaderResources(0, 1, srv.GetAddressOf());
		for (unsigned i = 0; i < 3; ++i) {
			context->CSSetShader(shaders[i].Get(), nullptr, 0);
			context->CSSetUnorderedAccessViews(0, 1, outputs[i].GetAddressOf(), nullptr);
			context->Dispatch(i == 2 ? 21 : 1, 1, 1);
		}
		ID3D11UnorderedAccessView *empty = nullptr;
		context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
		context->CopyResource(staging.Get(), output.Get());
		D3D11_MAPPED_SUBRESOURCE mapped;
		check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		if (fwrite(mapped.pData, 4, count, stdout) != count || fflush(stdout))
			return 1;
		context->Unmap(staging.Get(), 0);
	}
	return ferror(stdin) ? 1 : 0;
}
