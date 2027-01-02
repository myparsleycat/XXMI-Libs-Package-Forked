#pragma once

#include <optional>
#include <string_view>

class CommandListState;

namespace ModEngine {

enum class Api { D3D11 = 11, D3D12 = 12, Vulkan = 13 };
enum class Feature { GameColor, GameDepth, WritableDepth, GameColorCopy, GameDepthCopy, TargetSwitch, SamplerSlots, Submit };

Api CurrentApi();
std::optional<Api> FindApi(std::wstring_view name);
std::optional<Feature> FindFeature(std::wstring_view name);
bool Supports(Feature feature);
bool Available(Feature feature, CommandListState *state);
bool HasSubmission(CommandListState *state);

}
