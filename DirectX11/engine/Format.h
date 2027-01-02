#pragma once

#include <dxgiformat.h>
#include <optional>
#include <string_view>

namespace ModEngine {

enum class ResourceQuery : unsigned char {
	Bound, Samples, ResourceFormat, ViewFormat, Class, IsDepth, IsSrgb, IsCompressed, Channels, ComponentType
};

std::optional<float> FormatConstant(std::wstring_view name);
float QueryFormat(ResourceQuery query, DXGI_FORMAT format, bool depth_binding);

}
