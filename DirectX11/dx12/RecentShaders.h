#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

struct Dx12PipelineInfo;
struct Dx12ShaderInfo;

namespace RecentShaders {
struct Usage {
	static Usage &Of(const Dx12ShaderInfo &shader);

	std::shared_ptr<const Dx12ShaderInfo> shader;
	Usage *next{};
	std::atomic<uint64_t> last{};
	std::atomic<uint64_t> hits{};
	uint64_t first{};
	uint64_t generation{};
};

extern std::atomic<bool> enabled;
void Configure(bool active, int seconds);
void Record(const Dx12PipelineInfo *pipeline);
void Expire();
void Dump();
}
