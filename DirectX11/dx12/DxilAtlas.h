#pragma once

#include <cstddef>
#include <string>
#include <vector>

class ShaderRegexGroup;
struct Dx12ShaderInfo;
struct DxilAtlas;

bool ParseDxilAtlas(const std::vector<std::string> &pattern, ShaderRegexGroup *group);
bool DxilAtlasMatches(const DxilAtlas &atlas, const Dx12ShaderInfo &shader);
bool PatchDxilAtlas(std::string *shader, size_t entry, const DxilAtlas &atlas);
