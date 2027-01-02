#include "Format.h"
#include "../TypelessFormat.h"
#include <DirectXTex.h>

namespace ModEngine {

enum class FormatClass { Unknown, Depth, Stencil, Color, Compressed, Typeless };

std::optional<float> FormatConstant(std::wstring_view name)
{
	static constexpr std::pair<std::wstring_view, float> values[] = {
		{L"depth", float(FormatClass::Depth)},
		{L"stencil", float(FormatClass::Stencil)},
		{L"color", float(FormatClass::Color)},
		{L"compressed", float(FormatClass::Compressed)},
		{L"typeless", float(FormatClass::Typeless)},
		{L"component_float", float(DirectX::FORMAT_TYPE_FLOAT)},
		{L"component_unorm", float(DirectX::FORMAT_TYPE_UNORM)},
		{L"component_snorm", float(DirectX::FORMAT_TYPE_SNORM)},
		{L"component_uint", float(DirectX::FORMAT_TYPE_UINT)},
		{L"component_sint", float(DirectX::FORMAT_TYPE_SINT)},
		{L"component_typeless", float(DirectX::FORMAT_TYPE_TYPELESS)},
	};
	for (const auto &[key, value] : values)
		if (name == key)
			return value;
	return std::nullopt;
}

static FormatClass classify(DXGI_FORMAT format, bool depth_binding)
{
	switch (format) {
	case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
	case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
		return FormatClass::Stencil;
	case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
	case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_D24_UNORM_S8_UINT:
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
		return FormatClass::Depth;
	case DXGI_FORMAT_R32_FLOAT:
	case DXGI_FORMAT_R16_UNORM:
	case DXGI_FORMAT_R32_TYPELESS:
	case DXGI_FORMAT_R16_TYPELESS:
	case DXGI_FORMAT_R24G8_TYPELESS:
	case DXGI_FORMAT_R32G8X24_TYPELESS:
		if (depth_binding)
			return FormatClass::Depth;
		break;
	}
	if (!DirectX::IsValid(format) || DirectX::IsVideo(format))
		return FormatClass::Unknown;
	if (DirectX::IsCompressed(format))
		return FormatClass::Compressed;
	return DirectX::IsTypeless(format) ? FormatClass::Typeless : FormatClass::Color;
}

static unsigned channels(DXGI_FORMAT format)
{
	switch (format) {
	case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
	case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
	case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
	case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
		return 1;
	}
	switch (MakeTypeless(format)) {
	case DXGI_FORMAT_R8_TYPELESS:
	case DXGI_FORMAT_R16_TYPELESS:
	case DXGI_FORMAT_R32_TYPELESS:
	case DXGI_FORMAT_A8_UNORM:
	case DXGI_FORMAT_R1_UNORM:
	case DXGI_FORMAT_BC4_TYPELESS:
		return 1;
	case DXGI_FORMAT_R8G8_TYPELESS:
	case DXGI_FORMAT_R16G16_TYPELESS:
	case DXGI_FORMAT_R32G32_TYPELESS:
	case DXGI_FORMAT_R24G8_TYPELESS:
	case DXGI_FORMAT_R32G8X24_TYPELESS:
	case DXGI_FORMAT_BC5_TYPELESS:
		return 2;
	case DXGI_FORMAT_R32G32B32_TYPELESS:
	case DXGI_FORMAT_B8G8R8X8_TYPELESS:
	case DXGI_FORMAT_B8G8R8X8_UNORM:
	case DXGI_FORMAT_R11G11B10_FLOAT:
	case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
	case DXGI_FORMAT_B5G6R5_UNORM:
	case DXGI_FORMAT_BC6H_TYPELESS:
		return 3;
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:
	case DXGI_FORMAT_R16G16B16A16_TYPELESS:
	case DXGI_FORMAT_R32G32B32A32_TYPELESS:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:
	case DXGI_FORMAT_R10G10B10A2_TYPELESS:
	case DXGI_FORMAT_B5G5R5A1_UNORM:
	case DXGI_FORMAT_B4G4R4A4_UNORM:
	case DXGI_FORMAT_BC1_TYPELESS:
	case DXGI_FORMAT_BC2_TYPELESS:
	case DXGI_FORMAT_BC3_TYPELESS:
	case DXGI_FORMAT_BC7_TYPELESS:
		return 4;
	default:
		return 0;
	}
}

float QueryFormat(ResourceQuery query, DXGI_FORMAT format, bool depth_binding)
{
	switch (query) {
	case ResourceQuery::Class: return float(classify(format, depth_binding));
	case ResourceQuery::IsDepth: return classify(format, depth_binding) == FormatClass::Depth;
	case ResourceQuery::IsSrgb: return DirectX::IsSRGB(format);
	case ResourceQuery::IsCompressed: return DirectX::IsCompressed(format);
	case ResourceQuery::Channels: return float(channels(format));
	case ResourceQuery::ComponentType:
		switch (format) {
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return DirectX::FORMAT_TYPE_UNORM;
		case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return DirectX::FORMAT_TYPE_FLOAT;
		case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
		case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT: return DirectX::FORMAT_TYPE_UINT;
		default: return DirectX::IsValid(format) ? float(DirectX::FormatDataType(format)) : -1.f;
		}
	default: return 0;
	}
}

}
