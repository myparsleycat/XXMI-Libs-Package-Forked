#include "../lock.h"
#include "../CommandList.h"
#include "../dx12/Bridge.h"
#include "../dx12/DrawPath.h"
#include "../vk/VkScope.h"
#include "Capabilities.h"

namespace ModEngine {

Api CurrentApi()
{
	if (VkModsHaveDevice())
		return Api::Vulkan;
	return dx12_shim ? Api::D3D12 : Api::D3D11;
}

std::optional<Api> FindApi(std::wstring_view name)
{
	if (name == L"d3d11") return Api::D3D11;
	if (name == L"d3d12") return Api::D3D12;
	if (name == L"vulkan") return Api::Vulkan;
	return std::nullopt;
}

std::optional<Feature> FindFeature(std::wstring_view name)
{
	static constexpr std::pair<std::wstring_view, Feature> names[] = {
		{L"game_color", Feature::GameColor},
		{L"game_depth", Feature::GameDepth},
		{L"writable_depth", Feature::WritableDepth},
		{L"submit", Feature::Submit},
		{L"game_color_copy", Feature::GameColorCopy},
		{L"game_depth_copy", Feature::GameDepthCopy},
		{L"target_switch", Feature::TargetSwitch},
		{L"sampler_slots", Feature::SamplerSlots},
	};
	for (const auto &[key, feature] : names)
		if (key == name)
			return feature;
	return std::nullopt;
}

bool Supports(Feature feature)
{
	switch (feature) {
	case Feature::GameColor:
	case Feature::GameDepth:
	case Feature::Submit:
		return true;
	case Feature::WritableDepth:
	case Feature::GameColorCopy:
	case Feature::GameDepthCopy:
	case Feature::TargetSwitch:
		return CurrentApi() != Api::Vulkan;
	case Feature::SamplerSlots:
		return CurrentApi() == Api::D3D11;
	}
	return false;
}

bool Available(Feature feature, CommandListState *state)
{
	if (!state || !state->mOrigContext1 || !Supports(feature))
		return false;
	const auto api = CurrentApi();
	if (feature == Feature::Submit)
		return HasSubmission(state);
	if (feature == Feature::SamplerSlots)
		return true;
	if (feature == Feature::TargetSwitch)
		return api == Api::D3D11 || Dx12ScopeCanChangeTargets();

	const bool depth = feature == Feature::GameDepth || feature == Feature::GameDepthCopy || feature == Feature::WritableDepth;
	const bool copy = feature == Feature::GameColorCopy || feature == Feature::GameDepthCopy;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> color;
	Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
	if (api == Api::D3D11) {
		state->mOrigContext1->OMGetRenderTargets(depth ? 0 : 1, depth ? nullptr : color.GetAddressOf(),
			depth ? dsv.GetAddressOf() : nullptr);
		if (feature != Feature::WritableDepth)
			return depth ? !!dsv : !!color;
	}
	if (feature == Feature::WritableDepth) {
		auto *target = api == Api::D3D11 ? dsv.Get() : Dx12ScopeDepthStencil();
		if (!target)
			return false;
		D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
		target->GetDesc(&desc);
		return !(desc.Flags & D3D11_DSV_READ_ONLY_DEPTH);
	}
	ID3D11View *view = depth ? static_cast<ID3D11View*>(Dx12ScopeDepthStencil()) : Dx12ScopeRenderTarget(0);
	if (!view || !copy)
		return view != nullptr;
	if (!Dx12ScopeCanChangeTargets())
		return false;
	Microsoft::WRL::ComPtr<ID3D11Resource> resource;
	view->GetResource(&resource);
	return resource && Dx12CanCopyGameTexture(Dx12ScopeCommandList(), resource.Get());
}

}
