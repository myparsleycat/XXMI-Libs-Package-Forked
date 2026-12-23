#pragma once

#include "../ShaderFingerprint/Record.h"
#include <atomic>

namespace ShaderRecords {

extern std::atomic<bool> enabled;
extern std::atomic<bool> capture;

void Observe(uint64_t hash, const void *code, size_t size);
void Observe(uint64_t hash, std::span<const uint32_t> code, const char *stage, std::string_view entry);
const ShaderFingerprint::Record *Find(uint64_t hash, std::string_view stage, std::string_view entry = {});
void SetCaptureDirectory(const wchar_t *directory);
void Save(const char *api, unsigned frame, unsigned draw,
	uint64_t hash, const char *stage, std::string_view entry = {});

}
