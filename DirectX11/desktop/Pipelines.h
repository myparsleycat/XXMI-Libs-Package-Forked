#pragma once

#include <cstdint>
#include <memory>
#include <string>

struct Dx12CmdState;
struct Dx12PipelineInfo;
struct Dx12RootSignatureInfo;

namespace DesktopAnalysis {
constexpr uint32_t pipeline_option = 1u << 28;

class PipelineBatch {
	struct Data;
	std::unique_ptr<Data> data;
public:
	PipelineBatch();
	~PipelineBatch();
	void Record(uint32_t frame, uint32_t draw, const Dx12CmdState &state,
		const Dx12PipelineInfo &pipeline, const Dx12RootSignatureInfo *signature);
	bool Write(const std::wstring &path);
};

PipelineBatch *Pipelines();
}
