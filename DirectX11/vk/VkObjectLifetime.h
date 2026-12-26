#pragma once

#include <unordered_map>
#include <vector>

#include "VkDrawPath.h"
#include "VkDump.h"
#include "../dx12/Bridge.h"

template <typename Handle>
struct RetainedObject {
	using Destroy = void (VKAPI_PTR *)(VkDevice, Handle, const VkAllocationCallbacks*);
	Handle handle;
	Destroy destroy;
};

struct RetainedObjects {
	std::vector<RetainedObject<VkShaderModule>> shaders;
	std::vector<RetainedObject<VkPipelineLayout>> pipeline_layouts;
	std::vector<RetainedObject<VkRenderPass>> render_passes;
	std::vector<RetainedObject<VkDescriptorSetLayout>> set_layouts;
};

static SRWLOCK retained_lock = SRWLOCK_INIT;
static std::unordered_map<VkDevice, RetainedObjects> retained_devices;

static void enable_retention(VkDevice device)
{
	retained_devices.try_emplace(device);
	vk_mods_active = true;
}

template <typename Handle>
static bool retain_object(std::vector<RetainedObject<Handle>> RetainedObjects::*objects, VkDevice device, Handle handle,
		const VkAllocationCallbacks *allocator, typename RetainedObject<Handle>::Destroy destroy)
{
	// The caller may release its allocator state as soon as vkDestroy* returns.
	if (!handle || allocator)
		return false;
	AcquireSRWLockExclusive(&retained_lock);
	// Downstream vkDestroyDevice hooks can still destroy their own objects after our drain.
	auto it = retained_devices.find(device);
	bool keep = it != retained_devices.end() && !Dx12IsD3D11Game();
	if (keep)
		(it->second.*objects).push_back({ handle, destroy });
	ReleaseSRWLockExclusive(&retained_lock);
	return keep;
}

// Callers hold the variant and shim locks before retained_lock while draining.
static void release_retained(VkDevice device, const RetainedObjects &objects)
{
	for (const auto &shader : objects.shaders) {
		VkModsForgetShaderModule(shader.handle);
		if (vk_dump_active)
			VkDumpForgetShaderModule(shader.handle);
	}
	for (const auto &layout : objects.set_layouts)
		VkModsForgetSetLayout(layout.handle);
	auto release = [device](const auto &handles) {
		for (const auto &object : handles)
			object.destroy(device, object.handle, NULL);
	};
	release(objects.shaders);
	release(objects.pipeline_layouts);
	release(objects.render_passes);
	release(objects.set_layouts);
}

static void release_retained(VkDevice device)
{
	if (auto it = retained_devices.find(device); it != retained_devices.end()) {
		release_retained(device, it->second);
		retained_devices.erase(it);
	}
}

void VkDisableModsForD3D11()
{
	if (!Dx12IsD3D11Game())
		return;
	AcquireSRWLockExclusive(&vk_variant_build_lock);
	Dx12ShimLock();
	AcquireSRWLockExclusive(&retained_lock);
	vk_mods_active = false;
	for (const auto &[device, objects] : retained_devices)
		release_retained(device, objects);
	retained_devices.clear();
	ReleaseSRWLockExclusive(&retained_lock);
	Dx12ShimUnlock();
	ReleaseSRWLockExclusive(&vk_variant_build_lock);
}
