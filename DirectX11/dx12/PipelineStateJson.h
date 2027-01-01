#pragma once

#include "../../ThirdPartyLibs/nlohmann/json.hpp"
#include "PipelineStream.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(DXGI_SAMPLE_DESC, Count, Quality)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_RENDER_TARGET_BLEND_DESC, BlendEnable, LogicOpEnable, SrcBlend, DestBlend,
	BlendOp, SrcBlendAlpha, DestBlendAlpha, BlendOpAlpha, LogicOp, RenderTargetWriteMask)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_BLEND_DESC, AlphaToCoverageEnable, IndependentBlendEnable, RenderTarget)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_RASTERIZER_DESC, FillMode, CullMode, FrontCounterClockwise, DepthBias,
	DepthBiasClamp, SlopeScaledDepthBias, DepthClipEnable, MultisampleEnable, AntialiasedLineEnable,
	ForcedSampleCount, ConservativeRaster)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_RASTERIZER_DESC1, FillMode, CullMode, FrontCounterClockwise, DepthBias,
	DepthBiasClamp, SlopeScaledDepthBias, DepthClipEnable, MultisampleEnable, AntialiasedLineEnable,
	ForcedSampleCount, ConservativeRaster)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_RASTERIZER_DESC2, FillMode, CullMode, FrontCounterClockwise, DepthBias,
	DepthBiasClamp, SlopeScaledDepthBias, DepthClipEnable, LineRasterizationMode, ForcedSampleCount, ConservativeRaster)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_DEPTH_STENCILOP_DESC, StencilFailOp, StencilDepthFailOp, StencilPassOp, StencilFunc)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_DEPTH_STENCILOP_DESC1, StencilFailOp, StencilDepthFailOp, StencilPassOp, StencilFunc,
	StencilReadMask, StencilWriteMask)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_DEPTH_STENCIL_DESC, DepthEnable, DepthWriteMask, DepthFunc, StencilEnable,
	StencilReadMask, StencilWriteMask, FrontFace, BackFace)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_DEPTH_STENCIL_DESC1, DepthEnable, DepthWriteMask, DepthFunc, StencilEnable,
	StencilReadMask, StencilWriteMask, FrontFace, BackFace, DepthBoundsTestEnable)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_DEPTH_STENCIL_DESC2, DepthEnable, DepthWriteMask, DepthFunc, StencilEnable,
	FrontFace, BackFace, DepthBoundsTestEnable)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(D3D12_RT_FORMAT_ARRAY, NumRenderTargets, RTFormats)
