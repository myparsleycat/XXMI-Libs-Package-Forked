#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <Windows.h>

#include "../../DirectX11/vk/VkObjectLifetime.h"

FILE *LogFile;
LogVerbosity gLogVerbosity = LogVerbosity::DISABLED;
std::atomic<bool> vk_mods_active;
bool vk_dump_active;
static std::atomic<bool> d3d11;
static std::atomic<unsigned> destroyed, forgotten;
static std::recursive_mutex shim_lock;
static bool check_variant_lock;
static VkDevice first_device = (VkDevice)1;
static VkDevice second_device = (VkDevice)2;
struct AllocatorState {
	unsigned destroys;
};

bool Dx12IsD3D11Game() { return d3d11; }
void VkModsForgetShaderModule(VkShaderModule) { forgotten++; }
void VkModsForgetSetLayout(VkDescriptorSetLayout) {}
Dx12LockAcquisition Dx12ShimLock()
{
	if (shim_lock.try_lock())
		return Dx12LockAcquisition::Immediate;
	shim_lock.lock();
	return Dx12LockAcquisition::Contended;
}
void Dx12ShimUnlock() { shim_lock.unlock(); }
void VkDumpForgetShaderModule(VkShaderModule) {}

static void require(bool condition)
{
	if (!condition) {
		std::fputs("FAIL: Vulkan retained-object lifetime\n", stderr);
		std::exit(1);
	}
}

template <typename Handle>
static void VKAPI_CALL destroy(VkDevice device, Handle handle, const VkAllocationCallbacks *allocator)
{
	require(device == first_device || device == second_device);
	require(handle != VK_NULL_HANDLE);
	if (check_variant_lock && !allocator) {
		const bool can_start_variant = TryAcquireSRWLockShared(&vk_variant_build_lock);
		if (can_start_variant)
			ReleaseSRWLockShared(&vk_variant_build_lock);
		require(!can_start_variant);
	}
	if (allocator) {
		auto state = static_cast<AllocatorState*>(allocator->pUserData);
		require(state != NULL);
		state->destroys++;
	}
	destroyed++;
}

template <typename Handle>
static void game_destroy(std::vector<RetainedObject<Handle>> RetainedObjects::*objects, VkDevice device,
		Handle handle, const VkAllocationCallbacks *allocator)
{
	if (!retain_object(objects, device, handle, allocator, destroy<Handle>))
		destroy(device, handle, allocator);
}

int main()
{
	enable_retention(first_device);
	auto allocator_state = new AllocatorState{};
	VkAllocationCallbacks allocator = {};
	allocator.pUserData = allocator_state;
	game_destroy(&RetainedObjects::shaders, first_device, (VkShaderModule)101, &allocator);
	game_destroy(&RetainedObjects::pipeline_layouts, first_device, (VkPipelineLayout)102, &allocator);
	game_destroy(&RetainedObjects::render_passes, first_device, (VkRenderPass)103, &allocator);
	game_destroy(&RetainedObjects::set_layouts, first_device, (VkDescriptorSetLayout)104, &allocator);
	require(allocator_state->destroys == 4 && destroyed == 4);
	delete allocator_state;
	allocator.pUserData = NULL;
	d3d11 = true;
	VkDisableModsForD3D11();
	require(destroyed == 4);
	destroyed = 0;
	d3d11 = false;
	enable_retention(first_device);
	game_destroy(&RetainedObjects::shaders, first_device, (VkShaderModule)1, NULL);
	game_destroy(&RetainedObjects::pipeline_layouts, first_device, (VkPipelineLayout)2, NULL);
	game_destroy(&RetainedObjects::render_passes, first_device, (VkRenderPass)3, NULL);
	game_destroy(&RetainedObjects::set_layouts, first_device, (VkDescriptorSetLayout)4, NULL);
	require(destroyed == 0);
	VkDisableModsForD3D11();
	require(vk_mods_active && destroyed == 0);
	d3d11 = true;
	check_variant_lock = true;
	VkDisableModsForD3D11();
	check_variant_lock = false;
	require(!vk_mods_active && destroyed == 4 && forgotten == 1);
	VkDisableModsForD3D11();
	require(destroyed == 4);
	game_destroy(&RetainedObjects::shaders, first_device, (VkShaderModule)5, NULL);
	game_destroy(&RetainedObjects::pipeline_layouts, first_device, (VkPipelineLayout)6, NULL);
	game_destroy(&RetainedObjects::render_passes, first_device, (VkRenderPass)7, NULL);
	game_destroy(&RetainedObjects::set_layouts, first_device, (VkDescriptorSetLayout)8, NULL);
	require(destroyed == 8);

	d3d11 = false;
	enable_retention(first_device);
	game_destroy(&RetainedObjects::shaders, first_device, (VkShaderModule)9, NULL);
	enable_retention(second_device);
	game_destroy(&RetainedObjects::shaders, second_device, (VkShaderModule)10, NULL);
	AcquireSRWLockExclusive(&vk_variant_build_lock);
	Dx12ShimLock();
	AcquireSRWLockExclusive(&retained_lock);
	release_retained(first_device);
	ReleaseSRWLockExclusive(&retained_lock);
	Dx12ShimUnlock();
	ReleaseSRWLockExclusive(&vk_variant_build_lock);
	require(destroyed == 9);
	// An overlay can destroy its own objects inside the downstream vkDestroyDevice.
	game_destroy(&RetainedObjects::render_passes, first_device, (VkRenderPass)11, NULL);
	require(destroyed == 10);
	d3d11 = true;
	VkDisableModsForD3D11();
	require(destroyed == 11);

	d3d11 = false;
	enable_retention(first_device);
	std::thread worker([] {
		for (unsigned i = 0; i < 10000; i++)
			game_destroy(&RetainedObjects::shaders, first_device, (VkShaderModule)(uintptr_t)(i + 11), NULL);
	});
	d3d11 = true;
	VkDisableModsForD3D11();
	worker.join();
	require(!vk_mods_active && destroyed == 10011);
	std::puts("PASS: D3D11 transition releases all four object kinds; later destroys pass through");
	std::puts("PASS: custom allocators destroy synchronously before their state is released");
	std::puts("PASS: device-scoped cleanup, repeat cleanup and concurrent destroys");
}
