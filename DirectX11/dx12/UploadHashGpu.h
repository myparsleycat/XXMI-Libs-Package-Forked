#pragma once

#include <atomic>
#include <wrl/client.h>

#include "Dx12Common.h"

class Dx12UploadHashPipeline {
	Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
	Microsoft::WRL::ComPtr<ID3D12Resource> table_upload, tables, partials;

public:
	static constexpr UINT BLOCK_BYTES = 2048;

	bool initialize(ID3D12Device *device);
	void upload_tables(ID3D12GraphicsCommandList *list) const;
	void record(ID3D12GraphicsCommandList *list, ID3D12Resource *source, UINT64 offset, UINT64 bytes,
		ID3D12Resource *readback, UINT64 at) const;
	static UINT64 readback_size(UINT64 bytes);
	static uint32_t finish(const BYTE *data, UINT64 bytes, uint32_t seed);
};

class Dx12UploadHashGpu {
	enum class State { Unused, Starting, Ready, Failed };
	std::atomic<State> state{State::Unused};
	HMODULE init_module = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Device> init_device;
	Dx12UploadHashPipeline pipeline;
	static void CALLBACK start(PTP_CALLBACK_INSTANCE instance, void *context);

public:
	bool starting() const { return state.load() == State::Starting; }
	const Dx12UploadHashPipeline *ready(ID3D12Device *device);
};
