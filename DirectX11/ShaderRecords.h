#pragma once

#include "../ShaderFingerprint/Selector.h"
#include <memory>
#include <unordered_map>
#include <atomic>

namespace ShaderRecords {

extern std::atomic<bool> enabled;
extern std::atomic<bool> capture;
extern std::atomic<bool> pending;
void LinkCommands();
bool Matches(uint64_t hash, const ShaderFingerprint::Selector &selector, std::string_view entry = {});
struct Replacement {
	std::vector<uint8_t> code;
	ShaderFingerprint::Features features;
	std::string entry;
};

struct Fix {
	ShaderFingerprint::Mode mode;
	std::optional<uint64_t> hash;
	std::array<std::shared_ptr<const Replacement>, 3> binaries;
};

extern std::atomic<bool> fixes;
void Configure(std::shared_ptr<const ShaderFingerprint::Rules> rules, size_t command_count = SIZE_MAX,
	std::vector<Fix> replacements = {});
std::vector<uint64_t> FixHashes();
std::shared_ptr<const Replacement> LookupFix(uint64_t hash, std::string_view entry = {});
std::unordered_map<uint64_t, std::vector<size_t>> Collect();

void Observe(uint64_t hash, const void *code, size_t size);
void Observe(uint64_t hash, std::span<const uint32_t> code, const char *stage, std::string_view entry);
const ShaderFingerprint::Record *Find(uint64_t hash, std::string_view stage, std::string_view entry = {});
void SetCaptureDirectory(const wchar_t *directory);
void Save(const char *api, unsigned frame, unsigned draw,
	uint64_t hash, const char *stage, std::string_view entry = {});

}
