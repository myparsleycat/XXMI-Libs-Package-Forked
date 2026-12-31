#pragma once

#include "Runtime.h"
#include "Resources.h"

class HackerInputLayout;
struct ResourceCopyInfo;

namespace Mesh {
bool capture_enabled();
BufferInput dx11_buffer(uint32_t slot, const ResourceCopyInfo &binding, const HackerInputLayout *layout);
BufferInput dx12_buffer(uint32_t slot);
BufferInput vulkan_buffer(uint32_t slot, const DrawCallInfo &call);
BufferInput scope_buffer(uint32_t slot, const DrawCallInfo &call);
void note_selection(uint32_t hash, uint32_t slot, const BufferInput &input);
std::optional<BufferFeatures> captured_features(Analysis &analysis, const BufferInput &input,
	const Snapshot &bytes, bool keep_rows);
std::string export_token(const BufferInput &input);
}
