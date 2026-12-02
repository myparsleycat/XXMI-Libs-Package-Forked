#include "VkHooks.h"
#include "VkObjectLifetime.h"

#include <vector>

#include "VkCommon.h"
#include "VkDrawPath.h"
#include "VkTextureDHash.h"
#include "VkDump.h"
#include "VkGpuTiming.h"

#include "util.h"
#include "../D3D11Wrapper.h"
#include "../DLLMainHook.h"
#include "../Globals.h"
#include "../profiling.h"
#include "../dx12/Bridge.h"

// The functions of a device we step into. All of them take a device, queue or
// command buffer first, which is what the continuation is found by.
#define VK_DEVICE_FUNCS(X) \
	X(DestroyDevice) \
	X(GetDeviceQueue) \
	X(GetDeviceQueue2) \
	X(CreateShaderModule) \
	X(DestroyShaderModule) \
	X(CreateGraphicsPipelines) \
	X(CreateComputePipelines) \
	X(DestroyPipeline) \
	X(CreatePipelineLayout) \
	X(DestroyPipelineLayout) \
	X(DestroyRenderPass) \
	X(CreateBuffer) \
	X(DestroyBuffer) \
	X(BindBufferMemory) \
	X(BindBufferMemory2) \
	X(AllocateMemory) \
	X(MapMemory) \
	X(UnmapMemory) \
	X(MapMemory2KHR) \
	X(UnmapMemory2KHR) \
	X(FreeMemory) \
	X(BeginCommandBuffer) 	X(CmdExecuteCommands) \
	X(FlushMappedMemoryRanges) \
	X(CmdCopyBuffer) \
	X(CmdCopyBuffer2) \
	X(CreateImage) \
	X(DestroyImage) \
	X(CreateImageView) \
	X(DestroyImageView) \
	X(CmdCopyBufferToImage) \
	X(CmdCopyImage) \
	X(CmdCopyImage2) \
	X(AllocateCommandBuffers) \
	X(FreeCommandBuffers) \
	X(ResetCommandBuffer) \
	X(ResetCommandPool) \
	X(DestroyCommandPool) \
	X(CmdBlitImage) \
	X(CmdBlitImage2) \
	X(CmdResolveImage) \
	X(CmdResolveImage2) \
	X(CmdClearColorImage) \
	X(CmdPipelineBarrier) \
	X(CmdPipelineBarrier2) \
	X(CmdCopyBufferToImage2) \
	X(CmdWaitEvents) \
	X(CmdWaitEvents2) \
	X(CmdUpdateBuffer) \
	X(CmdFillBuffer) \
	X(CmdBindPipeline) \
	X(CmdBindVertexBuffers) \
	X(CmdBindVertexBuffers2) \
	X(CmdBindIndexBuffer) \
	X(CmdBindIndexBuffer2KHR) \
	X(CreateDescriptorSetLayout) \
	X(DestroyDescriptorSetLayout) \
	X(AllocateDescriptorSets) \
	X(UpdateDescriptorSets) \
	X(CreateDescriptorUpdateTemplate) \
	X(UpdateDescriptorSetWithTemplate) \
	X(CmdBindDescriptorSets) \
	X(CmdBindDescriptorSets2KHR) \
	X(CmdPushDescriptorSetKHR) \
	X(CmdPushDescriptorSetWithTemplateKHR) \
	X(CmdPushDescriptorSet2KHR) \
	X(CmdPushDescriptorSetWithTemplate2KHR) \
	X(CmdBindShadersEXT) \
	X(QueueSubmit) \
	X(QueueSubmit2) \
	X(QueueWaitIdle) \
	X(DeviceWaitIdle) \
	X(CmdDraw) \
	X(CmdDrawIndexed) \
	X(CmdDrawIndirect) \
	X(CmdDrawIndexedIndirect) \
	X(CmdDrawIndirectCount) \
	X(CmdDrawIndexedIndirectCount) \
	X(CmdDispatch) \
	X(QueuePresentKHR)

struct VkFuncs {
#define X(name) PFN_vk##name name;
	VK_DEVICE_FUNCS(X)
#undef X
};

// What vkGetDeviceProcAddr says of a device, which is where a call to it
// continues. key is what the loader has put at the start of the device and of
// everything that belongs to it, NULL for a slot that is free.
struct VkDispatch {
	void *volatile key;
	VkDevice device;
	VkFuncs next;
	// VK_NV_low_latency2, which no export of the loader has: kept out of
	// VK_DEVICE_FUNCS, whose functions are hooked at the exports as well
	PFN_vkSetLatencyMarkerNV next_set_latency_marker;
};

static VkDispatch dispatch_tables[8];
static SRWLOCK dispatch_lock = SRWLOCK_INIT;

// The originals of the exports, which find the device's functions like the
// loader does for whoever calls an export: where a call goes for a device we
// have no table of
static VkFuncs exports;

volatile UINT vk_frame;

static PFN_vkCreateInstance fnOrigCreateInstance;
static PFN_vkCreateDevice fnOrigCreateDevice;
static PFN_vkGetDeviceProcAddr fnOrigGetDeviceProcAddr;
static PFN_vkGetInstanceProcAddr fnOrigGetInstanceProcAddr;
// The instance has a messenger of ours for VkModsAddressBinding
static bool binding_messenger;

static bool mods_enabled()
{
	return G->bIntendedTargetExe && G->extended_rendering && !Dx12IsD3D11Game();
}

static inline const VkDispatch* find_dispatch(void *handle)
{
	void *key = *(void**)handle;
	unsigned i;

	for (i = 0; i < ARRAYSIZE(dispatch_tables); i++) {
		if (dispatch_tables[i].key == key)
			return &dispatch_tables[i];
	}
	return NULL;
}

#define X(name) \
	static inline PFN_vk##name next_##name(void *handle) \
	{ \
		const VkDispatch *dispatch = find_dispatch(handle); \
		return dispatch && dispatch->next.name ? dispatch->next.name : exports.name; \
	}
VK_DEVICE_FUNCS(X)
#undef X

// -----------------------------------------------------------------------------

static void VKAPI_CALL Hooked_vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator)
{
	PFN_vkDestroyDevice next = next_DestroyDevice(device);
	unsigned i;

	if (device) {
		AcquireSRWLockExclusive(&dispatch_lock);
		for (i = 0; i < ARRAYSIZE(dispatch_tables); i++) {
			if (dispatch_tables[i].device == device) {
				dispatch_tables[i].key = NULL;
				dispatch_tables[i].device = NULL;
			}
		}
		ReleaseSRWLockExclusive(&dispatch_lock);
		VkDHashForgetDevice(device);
		VkModsForgetDevice(device);
		VkGpuTimingForgetDevice(device);
		AcquireSRWLockExclusive(&retained_lock);
		release_retained(device);
		ReleaseSRWLockExclusive(&retained_lock);
		VkLogInfo("vkDestroyDevice(%p)\n", device);
	}

	next(device, allocator);
}

static VkResult VKAPI_CALL Hooked_vkQueueWaitIdle(VkQueue queue)
{
	VkResult result = next_QueueWaitIdle(queue)(queue);
	if (vk_mods_active && result == VK_SUCCESS && G->track_texture_subresources)
		VkDHashIdle(VK_NULL_HANDLE, queue);
	return result;
}

static VkResult VKAPI_CALL Hooked_vkDeviceWaitIdle(VkDevice device)
{
	VkResult result = next_DeviceWaitIdle(device)(device);
	if (vk_mods_active && result == VK_SUCCESS && G->track_texture_subresources)
		VkDHashIdle(device, VK_NULL_HANDLE);
	return result;
}

static void VKAPI_CALL Hooked_vkGetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
	next_GetDeviceQueue(device)(device, family, index, queue);
	if (vk_mods_active && queue && *queue) {
		VkModsQueue(device, *queue, family);
		VkGpuTimingQueue(device, *queue, family);
		VkDHashQueue(device, *queue, family);
	}
}

static void VKAPI_CALL Hooked_vkGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *queue)
{
	next_GetDeviceQueue2(device)(device, info, queue);
	if (vk_mods_active && info && queue && *queue) {
		VkModsQueue(device, *queue, info->queueFamilyIndex);
		VkGpuTimingQueue(device, *queue, info->queueFamilyIndex);
		if (!info->flags)
			VkDHashQueue(device, *queue, info->queueFamilyIndex);
	}
}

static VkResult VKAPI_CALL Hooked_vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkShaderModule *module)
{
	VkResult result = next_CreateShaderModule(device)(device, info, allocator, module);

	if (result == VK_SUCCESS && module && *module) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (vk_dump_active)
			VkDumpShaderModule(*module, info);
		if (vk_mods_active)
			VkModsShaderModule(*module, info);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyShaderModule(VkDevice device, VkShaderModule module, const VkAllocationCallbacks *allocator)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

	// Kept, like the two below: a pipeline of the game may be made again
	// for the vertices of a mod, of what it was created from
	if (retain_object(&retained_shaders, device, module, allocator, next_DestroyShaderModule(device)))
		return;
	if (allocator)
		VkModsRetirePipelineObject(VK_OBJECT_TYPE_SHADER_MODULE, (uint64_t)module);
	if (module && vk_dump_active)
		VkDumpForgetShaderModule(module);
	if (module)
		VkModsForgetShaderModule(module);
	Profiling::Spike::Scope::Paused driver(spike);
	next_DestroyShaderModule(device)(device, module, allocator);
}

static VkResult VKAPI_CALL Hooked_vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
		const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines)
{
	VkResult result = next_CreateGraphicsPipelines(device)(device, cache, count, infos, allocator, pipelines);
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
	uint32_t i;

	// Also where only some were created
	for (i = 0; pipelines && i < count; i++) {
		if (result < 0 || !pipelines[i])
			continue;
		if (vk_dump_active)
			VkDumpGraphicsPipeline(pipelines[i], &infos[i]);
		if (vk_mods_active)
			VkModsGraphicsPipeline(pipelines[i], &infos[i]);
	}
	return result;
}

static VkResult VKAPI_CALL Hooked_vkCreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
		const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines)
{
	VkResult result = next_CreateComputePipelines(device)(device, cache, count, infos, allocator, pipelines);
	uint32_t i;

	for (i = 0; pipelines && i < count; i++) {
		if (result >= 0 && pipelines[i] && vk_dump_active)
			VkDumpComputePipeline(pipelines[i], &infos[i]);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *allocator)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (pipeline && vk_dump_active)
			VkDumpForgetPipeline(pipeline);
		if (pipeline && vk_mods_active)
			VkModsForgetPipeline(pipeline);
	}
	next_DestroyPipeline(device)(device, pipeline, allocator);
}

static VkResult VKAPI_CALL Hooked_vkCreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkPipelineLayout *layout)
{
	VkResult result = next_CreatePipelineLayout(device)(device, info, allocator, layout);

	if (result == VK_SUCCESS && layout && *layout && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsPipelineLayout(*layout, info);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyPipelineLayout(VkDevice device, VkPipelineLayout layout, const VkAllocationCallbacks *allocator)
{
	if (!retain_object(&retained_pipeline_layouts, device, layout, allocator, next_DestroyPipelineLayout(device))) {
		if (allocator)
			VkModsRetirePipelineObject(VK_OBJECT_TYPE_PIPELINE_LAYOUT, (uint64_t)layout);
		if (layout)
			VkModsForgetPipelineLayout(layout);
		next_DestroyPipelineLayout(device)(device, layout, allocator);
	}
}

static void VKAPI_CALL Hooked_vkDestroyRenderPass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks *allocator)
{
	if (!retain_object(&retained_render_passes, device, pass, allocator, next_DestroyRenderPass(device))) {
		if (allocator)
			VkModsRetirePipelineObject(VK_OBJECT_TYPE_RENDER_PASS, (uint64_t)pass);
		next_DestroyRenderPass(device)(device, pass, allocator);
	}
}

static VkResult VKAPI_CALL Hooked_vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkBuffer *buffer)
{
	VkResult result = next_CreateBuffer(device)(device, info, allocator, buffer);

	if (result == VK_SUCCESS && buffer && *buffer) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (vk_dump_active)
			VkDumpBufferCreated(*buffer, info);
		if (vk_mods_active)
			VkModsBufferCreated(*buffer, info);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (buffer && vk_dump_active)
			VkDumpForgetBuffer(buffer);
		if (buffer && vk_mods_active)
			VkModsForgetBuffer(buffer);
	}
	next_DestroyBuffer(device)(device, buffer, allocator);
}

static void buffer_bound(VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

	if (vk_dump_active)
		VkDumpBufferBound(buffer, memory, offset);
	if (vk_mods_active)
		VkModsBufferBound(buffer, memory, offset);
}

static VkResult VKAPI_CALL Hooked_vkBindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
	VkResult result = next_BindBufferMemory(device)(device, buffer, memory, offset);

	if (result == VK_SUCCESS)
		buffer_bound(buffer, memory, offset);
	return result;
}

static VkResult VKAPI_CALL Hooked_vkBindBufferMemory2(VkDevice device, uint32_t count, const VkBindBufferMemoryInfo *infos)
{
	VkResult result = next_BindBufferMemory2(device)(device, count, infos);
	uint32_t i;

	for (i = 0; result == VK_SUCCESS && i < count; i++)
		buffer_bound(infos[i].buffer, infos[i].memory, infos[i].memoryOffset);
	return result;
}

static VkResult VKAPI_CALL Hooked_vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
		const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
	VkResult result = next_AllocateMemory(device)(device, info, allocator, memory);

	if (result == VK_SUCCESS && vk_mods_active && info && memory && *memory) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsMemoryAllocated(device, *memory, info);
	}
	return result;
}

// What the draw path reads through a mapping of its own must not have the
// game map, unmap or free the same memory meanwhile
static SRWLOCK* lock_memory(VkDeviceMemory memory)
{
	SRWLOCK *lock = memory && vk_mods_active ? VkModsMapLock(memory) : NULL;

	if (lock) {
		Profiling::Spike::Scope spike(Profiling::Spike::LOCK_WAIT, L"memory the draw path reads (Vulkan)");
		AcquireSRWLockExclusive(lock);
	}
	return lock;
}

static void unlock_memory(SRWLOCK *lock)
{
	if (lock)
		ReleaseSRWLockExclusive(lock);
}

static VkResult VKAPI_CALL Hooked_vkMapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
		VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_MEMORY);
	SRWLOCK *lock = lock_memory(memory);
	VkResult result;

	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_MapMemory(device)(device, memory, offset, size, flags, data);
	}

	if (result == VK_SUCCESS && data && *data) {
		if (vk_dump_active)
			VkDumpMemoryMapped(memory, offset, size, *data);
		if (vk_mods_active)
			VkModsMemoryMapped(memory, offset, size, *data);
	}
	unlock_memory(lock);
	return result;
}

static void VKAPI_CALL Hooked_vkUnmapMemory(VkDevice device, VkDeviceMemory memory)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_MEMORY);
	SRWLOCK *lock = lock_memory(memory);

	if (vk_dump_active)
		VkDumpMemoryUnmapped(memory);
	if (vk_mods_active)
		VkModsMemoryUnmapped(memory);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		next_UnmapMemory(device)(device, memory);
	}
	unlock_memory(lock);
}

// Also what Vulkan 1.4 has as vkMapMemory2 and vkUnmapMemory2, see
// Hooked_vkGetDeviceProcAddr
static VkResult VKAPI_CALL Hooked_vkMapMemory2KHR(VkDevice device, const VkMemoryMapInfoKHR *info, void **data)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_MEMORY);
	SRWLOCK *lock = lock_memory(info ? info->memory : VK_NULL_HANDLE);
	VkResult result;

	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_MapMemory2KHR(device)(device, info, data);
	}

	if (result == VK_SUCCESS && info && data && *data) {
		if (vk_dump_active)
			VkDumpMemoryMapped(info->memory, info->offset, info->size, *data);
		if (vk_mods_active)
			VkModsMemoryMapped(info->memory, info->offset, info->size, *data);
	}
	unlock_memory(lock);
	return result;
}

static VkResult VKAPI_CALL Hooked_vkUnmapMemory2KHR(VkDevice device, const VkMemoryUnmapInfoKHR *info)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_MEMORY);
	SRWLOCK *lock = lock_memory(info ? info->memory : VK_NULL_HANDLE);
	VkResult result;

	if (info && vk_dump_active)
		VkDumpMemoryUnmapped(info->memory);
	if (info && vk_mods_active)
		VkModsMemoryUnmapped(info->memory);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_UnmapMemory2KHR(device)(device, info);
	}
	// Still mapped, where is not known: nothing reads it, and it is not
	// mapped again here
	if (result != VK_SUCCESS && info && vk_mods_active)
		VkModsMemoryMapped(info->memory, 0, VK_WHOLE_SIZE, NULL);
	unlock_memory(lock);
	return result;
}

static void VKAPI_CALL Hooked_vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_MEMORY);
	SRWLOCK *lock = lock_memory(memory);

	if (memory && vk_dump_active)
		VkDumpMemoryUnmapped(memory);
	if (memory && vk_mods_active)
		VkModsMemoryFreed(memory);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		next_FreeMemory(device)(device, memory, allocator);
	}
	unlock_memory(lock);
}

static VkResult VKAPI_CALL Hooked_vkBeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);
	VkResult result;

	if (vk_dump_active)
		VkDumpBeginCommands(cmd);
	if (vk_mods_active)
		VkModsBeginCommands(cmd);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_BeginCommandBuffer(cmd)(cmd, info);
	}
	if (vk_mods_active && result == VK_SUCCESS) {
		VkDHashBegin(cmd);
		VkModsCommandsBegun(cmd);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkCmdExecuteCommands(VkCommandBuffer cmd, uint32_t count, const VkCommandBuffer *cmds)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active) {
			VkDHashExecute(cmd, count, cmds);
			VkModsExecuteCommands(cmd, count, cmds);
		}
	}
	next_CmdExecuteCommands(cmd)(cmd, count, cmds);
}

static VkResult VKAPI_CALL Hooked_vkCreateImage(VkDevice device, const VkImageCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkImage *image)
{
	VkResult result = next_CreateImage(device)(device, info, allocator, image);

	if (result == VK_SUCCESS && image && *image && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkDHashImage(device, *image, *info);
		VkModsImageCreated(*image, info);
	}
	return result;
}

static VkResult VKAPI_CALL Hooked_vkCreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkImageView *view)
{
	VkResult result = next_CreateImageView(device)(device, info, allocator, view);

	if (result == VK_SUCCESS && view && *view && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsImageView(*view, info);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks *allocator)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (view && vk_mods_active) {
			VkDHashForgetView(view);
			VkModsForgetImageView(view);
		}
	}
	next_DestroyImageView(device)(device, view, allocator);
}

static void VKAPI_CALL Hooked_vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (image && vk_mods_active) {
			VkDHashForgetImage(image);
			VkModsForgetImage(image);
		}
	}
	next_DestroyImage(device)(device, image, allocator);
}

static VkResult VKAPI_CALL Hooked_vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info, VkCommandBuffer *cmds)
{
	VkResult result = next_AllocateCommandBuffers(device)(device, info, cmds);
	if (vk_mods_active && result == VK_SUCCESS)
		VkDHashAllocated(info->commandPool, info->commandBufferCount, cmds);
	return result;
}

static void VKAPI_CALL Hooked_vkFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer *cmds)
{
	if (vk_mods_active && count)
		VkDHashFree(pool, count, cmds);
	next_FreeCommandBuffers(device)(device, pool, count, cmds);
}

static VkResult VKAPI_CALL Hooked_vkResetCommandBuffer(VkCommandBuffer cmd, VkCommandBufferResetFlags flags)
{
	VkResult result = next_ResetCommandBuffer(cmd)(cmd, flags);
	if (vk_mods_active && result == VK_SUCCESS)
		VkDHashBegin(cmd);
	return result;
}

static VkResult VKAPI_CALL Hooked_vkResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
	VkResult result = next_ResetCommandPool(device)(device, pool, flags);
	if (vk_mods_active && result == VK_SUCCESS)
		VkDHashResetPool(pool, false);
	return result;
}

static void VKAPI_CALL Hooked_vkDestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *allocator)
{
	if (vk_mods_active)
		VkDHashResetPool(pool, true);
	next_DestroyCommandPool(device)(device, pool, allocator);
}

static void VKAPI_CALL Hooked_vkCmdClearColorImage(VkCommandBuffer cmd, VkImage image, VkImageLayout layout,
	const VkClearColorValue *color, uint32_t count, const VkImageSubresourceRange *ranges)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i) {
			const auto &range = ranges[i];
			for (uint32_t mip = range.baseMipLevel; mip < 16 && mip - range.baseMipLevel < range.levelCount; ++mip)
				VkDHashChange(cmd, image, mip);
		}
	next_CmdClearColorImage(cmd)(cmd, image, layout, color, count, ranges);
}

static DHashRect transfer_rect(VkOffset3D offset, VkExtent3D extent)
{
	return {uint32_t(offset.x), uint32_t(offset.y), uint32_t(offset.x) + extent.width, uint32_t(offset.y) + extent.height};
}

static DHashRect blit_rect(const VkOffset3D (&offsets)[2])
{
	return {uint32_t((std::min)(offsets[0].x, offsets[1].x)), uint32_t((std::min)(offsets[0].y, offsets[1].y)),
		uint32_t((std::max)(offsets[0].x, offsets[1].x)), uint32_t((std::max)(offsets[0].y, offsets[1].y))};
}

static void VKAPI_CALL Hooked_vkCmdBlitImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst,
	VkImageLayout dst_layout, uint32_t count, const VkImageBlit *regions, VkFilter filter)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i)
			VkDHashChange(cmd, dst, regions[i].dstSubresource.mipLevel,
				blit_rect(regions[i].dstOffsets), src, regions[i].srcSubresource.mipLevel);
	next_CmdBlitImage(cmd)(cmd, src, src_layout, dst, dst_layout, count, regions, filter);
}

static void VKAPI_CALL Hooked_vkCmdBlitImage2(VkCommandBuffer cmd, const VkBlitImageInfo2 *info)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < info->regionCount; ++i)
			VkDHashChange(cmd, info->dstImage, info->pRegions[i].dstSubresource.mipLevel,
				blit_rect(info->pRegions[i].dstOffsets), info->srcImage, info->pRegions[i].srcSubresource.mipLevel);
	next_CmdBlitImage2(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdResolveImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst,
	VkImageLayout dst_layout, uint32_t count, const VkImageResolve *regions)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i)
			VkDHashChange(cmd, dst, regions[i].dstSubresource.mipLevel,
				transfer_rect(regions[i].dstOffset, regions[i].extent));
	next_CmdResolveImage(cmd)(cmd, src, src_layout, dst, dst_layout, count, regions);
}

static void VKAPI_CALL Hooked_vkCmdResolveImage2(VkCommandBuffer cmd, const VkResolveImageInfo2 *info)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < info->regionCount; ++i)
			VkDHashChange(cmd, info->dstImage, info->pRegions[i].dstSubresource.mipLevel,
				transfer_rect(info->pRegions[i].dstOffset, info->pRegions[i].extent));
	next_CmdResolveImage2(cmd)(cmd, info);
}

static void dhash_barriers(VkCommandBuffer cmd, const VkDependencyInfo &info)
{
	for (uint32_t i = 0; i < info.imageMemoryBarrierCount; ++i) {
		const auto &b = info.pImageMemoryBarriers[i];
		VkDHashBarrier(cmd, b.image, b.subresourceRange, b.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && b.oldLayout != b.newLayout);
	}
}

static void VKAPI_CALL Hooked_vkCmdPipelineBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst,
	VkDependencyFlags flags, uint32_t n, const VkMemoryBarrier *memory, uint32_t b, const VkBufferMemoryBarrier *buffers,
	uint32_t count, const VkImageMemoryBarrier *images)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i)
			VkDHashBarrier(cmd, images[i].image, images[i].subresourceRange, images[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
	next_CmdPipelineBarrier(cmd)(cmd, src, dst, flags, n, memory, b, buffers, count, images);
}

static void VKAPI_CALL Hooked_vkCmdPipelineBarrier2(VkCommandBuffer cmd, const VkDependencyInfo *info)
{
	if (vk_mods_active && G->track_texture_subresources)
		dhash_barriers(cmd, *info);
	next_CmdPipelineBarrier2(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdWaitEvents(VkCommandBuffer cmd, uint32_t events, const VkEvent *list,
	VkPipelineStageFlags src, VkPipelineStageFlags dst, uint32_t n, const VkMemoryBarrier *memory,
	uint32_t b, const VkBufferMemoryBarrier *buffers, uint32_t count, const VkImageMemoryBarrier *images)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i)
			VkDHashBarrier(cmd, images[i].image, images[i].subresourceRange, images[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
	next_CmdWaitEvents(cmd)(cmd, events, list, src, dst, n, memory, b, buffers, count, images);
}

static void VKAPI_CALL Hooked_vkCmdWaitEvents2(VkCommandBuffer cmd, uint32_t count, const VkEvent *events, const VkDependencyInfo *infos)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < count; ++i)
			dhash_barriers(cmd, infos[i]);
	next_CmdWaitEvents2(cmd)(cmd, count, events, infos);
}

static void VKAPI_CALL Hooked_vkCmdCopyBufferToImage2(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2 *info)
{
	if (vk_mods_active && G->track_texture_subresources)
		for (uint32_t i = 0; i < info->regionCount; ++i)
			VkDHashChange(cmd, info->dstImage, info->pRegions[i].imageSubresource.mipLevel,
				transfer_rect(info->pRegions[i].imageOffset, info->pRegions[i].imageExtent));
	next_CmdCopyBufferToImage2(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdCopyBufferToImage(VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout layout,
		uint32_t count, const VkBufferImageCopy *regions)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active) {
			if (G->track_texture_subresources)
				for (uint32_t i = 0; i < count; ++i)
					VkDHashChange(cmd, dst, regions[i].imageSubresource.mipLevel,
						transfer_rect(regions[i].imageOffset, regions[i].imageExtent));
			VkModsCopyBufferToImage(src, dst, count, regions);
		}
	}
	next_CmdCopyBufferToImage(cmd)(cmd, src, dst, layout, count, regions);
}

static void VKAPI_CALL Hooked_vkCmdCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst,
		VkImageLayout dst_layout, uint32_t count, const VkImageCopy *regions)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active) {
			if (G->track_texture_subresources)
				for (uint32_t i = 0; i < count; ++i)
					VkDHashChange(cmd, dst, regions[i].dstSubresource.mipLevel,
						transfer_rect(regions[i].dstOffset, regions[i].extent), src, regions[i].srcSubresource.mipLevel,
						transfer_rect(regions[i].srcOffset, regions[i].extent));
			VkModsCopyImage(src, dst, count, regions);
		}
	}
	next_CmdCopyImage(cmd)(cmd, src, src_layout, dst, dst_layout, count, regions);
}

static void VKAPI_CALL Hooked_vkCmdCopyImage2(VkCommandBuffer cmd, const VkCopyImageInfo2 *info)
{
	uint32_t i;

	if (vk_mods_active) {
		std::vector<VkImageCopy> regions(info->regionCount);

		for (i = 0; i < info->regionCount; i++) {
			const VkImageCopy2 &region = info->pRegions[i];
			regions[i] = { region.srcSubresource, region.srcOffset, region.dstSubresource, region.dstOffset, region.extent };
		}
		if (G->track_texture_subresources)
			for (const auto &region : regions)
				VkDHashChange(cmd, info->dstImage, region.dstSubresource.mipLevel,
					transfer_rect(region.dstOffset, region.extent), info->srcImage, region.srcSubresource.mipLevel,
					transfer_rect(region.srcOffset, region.extent));
		VkModsCopyImage(info->srcImage, info->dstImage, info->regionCount, regions.data());
	}
	next_CmdCopyImage2(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdCopyBuffer(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, uint32_t count, const VkBufferCopy *regions)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpCopyBuffer(src, dst, count, regions);
		if (vk_mods_active)
			VkModsCopyBuffer(cmd, src, dst, count, regions);
	}
	next_CmdCopyBuffer(cmd)(cmd, src, dst, count, regions);
}

static void VKAPI_CALL Hooked_vkCmdCopyBuffer2(VkCommandBuffer cmd, const VkCopyBufferInfo2 *info)
{
	uint32_t i;

	if (vk_dump_active || vk_mods_active) {
		std::vector<VkBufferCopy> regions(info->regionCount);

		for (i = 0; i < info->regionCount; i++)
			regions[i] = { info->pRegions[i].srcOffset, info->pRegions[i].dstOffset, info->pRegions[i].size };
		if (vk_dump_active)
			VkDumpCopyBuffer(info->srcBuffer, info->dstBuffer, info->regionCount, regions.data());
		if (vk_mods_active)
			VkModsCopyBuffer(cmd, info->srcBuffer, info->dstBuffer, info->regionCount, regions.data());
	}
	next_CmdCopyBuffer2(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdUpdateBuffer(VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, const void *data)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpUpdateBuffer(dst, bytes);
		if (vk_mods_active)
			VkModsUpdateBuffer(cmd, dst, offset, bytes, data);
	}
	next_CmdUpdateBuffer(cmd)(cmd, dst, offset, bytes, data);
}

static void VKAPI_CALL Hooked_vkCmdFillBuffer(VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, uint32_t data)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active)
			VkModsFillBuffer(cmd, dst, offset, bytes);
	}
	next_CmdFillBuffer(cmd)(cmd, dst, offset, bytes, data);
}

static VkResult VKAPI_CALL Hooked_vkFlushMappedMemoryRanges(VkDevice device, uint32_t count, const VkMappedMemoryRange *ranges)
{
	if (vk_dump_active)
		VkDumpFlush(count, ranges);
	return next_FlushMappedMemoryRanges(device)(device, count, ranges);
}

static void VKAPI_CALL Hooked_vkCmdBindPipeline(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipeline pipeline)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpBindPipeline(cmd, bind_point, pipeline);
		if (vk_mods_active)
			VkModsBindPipeline(cmd, bind_point, pipeline);
	}
	next_CmdBindPipeline(cmd)(cmd, bind_point, pipeline);
}

static void VKAPI_CALL Hooked_vkCmdBindVertexBuffers(VkCommandBuffer cmd, uint32_t first, uint32_t count,
		const VkBuffer *buffers, const VkDeviceSize *offsets)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpBindVertexBuffers(cmd, first, count, buffers, offsets);
		if (vk_mods_active)
			VkModsBindVertexBuffers(cmd, first, count, buffers, offsets);
	}
	next_CmdBindVertexBuffers(cmd)(cmd, first, count, buffers, offsets);
}

static void VKAPI_CALL Hooked_vkCmdBindIndexBuffer(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpBindIndexBuffer(cmd, buffer, offset, type);
		if (vk_mods_active)
			VkModsBindIndexBuffer(cmd, buffer, offset, type);
	}
	next_CmdBindIndexBuffer(cmd)(cmd, buffer, offset, type);
}

static void VKAPI_CALL Hooked_vkCmdBindVertexBuffers2(VkCommandBuffer cmd, uint32_t first, uint32_t count,
		const VkBuffer *buffers, const VkDeviceSize *offsets, const VkDeviceSize *sizes, const VkDeviceSize *strides)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpBindVertexBuffers(cmd, first, count, buffers, offsets);
		// Bound again with vkCmdBindVertexBuffers after the draws of mods,
		// which leaves the strides as they are and binds the rest of each
		// buffer from the offset on
		if (vk_mods_active)
			VkModsBindVertexBuffers(cmd, first, count, buffers, offsets);
	}
	next_CmdBindVertexBuffers2(cmd)(cmd, first, count, buffers, offsets, sizes, strides);
}

static void VKAPI_CALL Hooked_vkCmdBindIndexBuffer2KHR(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
		VkIndexType type)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_dump_active)
			VkDumpBindIndexBuffer(cmd, buffer, offset, type);
		if (vk_mods_active)
			VkModsBindIndexBuffer(cmd, buffer, offset, type);
	}
	next_CmdBindIndexBuffer2KHR(cmd)(cmd, buffer, offset, size, type);
}

static VkResult VKAPI_CALL Hooked_vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDescriptorSetLayout *layout)
{
	VkResult result = next_CreateDescriptorSetLayout(device)(device, info, allocator, layout);

	if (result == VK_SUCCESS && layout && *layout && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsSetLayout(*layout, info);
	}
	return result;
}

// Kept while mods draw: a set the game still draws with may have been made of
// it, and a set of ours like it is then written, which Vulkan only allows
// while the layout lives. Its handle is not given out again either.
static void VKAPI_CALL Hooked_vkDestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout, const VkAllocationCallbacks *allocator)
{
	if (!retain_object(&retained_set_layouts, device, layout, allocator, next_DestroyDescriptorSetLayout(device))) {
		VkModsForgetSetLayout(layout);
		next_DestroyDescriptorSetLayout(device)(device, layout, allocator);
		return;
	}
	if (layout)
		VkModsSetLayoutKept();
}

static VkResult VKAPI_CALL Hooked_vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets)
{
	VkResult result = next_AllocateDescriptorSets(device)(device, info, sets);

	if (result == VK_SUCCESS && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsSetsAllocated(info, sets);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkUpdateDescriptorSets(VkDevice device, uint32_t write_count, const VkWriteDescriptorSet *writes,
		uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (vk_mods_active)
			VkModsSetsUpdated(write_count, writes, copy_count, copies);
	}
	next_UpdateDescriptorSets(device)(device, write_count, writes, copy_count, copies);
}

static VkResult VKAPI_CALL Hooked_vkCreateDescriptorUpdateTemplate(VkDevice device, const VkDescriptorUpdateTemplateCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDescriptorUpdateTemplate *update_template)
{
	VkResult result = next_CreateDescriptorUpdateTemplate(device)(device, info, allocator, update_template);

	if (result == VK_SUCCESS && update_template && *update_template && vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);
		VkModsUpdateTemplate(*update_template, info);
	}
	return result;
}

static void VKAPI_CALL Hooked_vkUpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet set,
		VkDescriptorUpdateTemplate update_template, const void *data)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_OBJECT);

		if (vk_mods_active)
			VkModsSetUpdatedWithTemplate(set, update_template, data);
	}
	next_UpdateDescriptorSetWithTemplate(device)(device, set, update_template, data);
}

static void VKAPI_CALL Hooked_vkCmdBindDescriptorSets(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
		uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t dynamic_count, const uint32_t *dynamic_offsets)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active)
			VkModsBindDescriptorSets(cmd, bind_point, layout, first, count, sets, dynamic_count, dynamic_offsets);
	}
	next_CmdBindDescriptorSets(cmd)(cmd, bind_point, layout, first, count, sets, dynamic_count, dynamic_offsets);
}

static void VKAPI_CALL Hooked_vkCmdBindDescriptorSets2KHR(VkCommandBuffer cmd, const VkBindDescriptorSetsInfoKHR *info)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active && info && (info->stageFlags & VK_MODS_GRAPHICS_STAGES)) {
			VkModsBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, info->layout, info->firstSet,
				info->descriptorSetCount, info->pDescriptorSets, info->dynamicOffsetCount, info->pDynamicOffsets);
		}
	}
	next_CmdBindDescriptorSets2KHR(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdPushDescriptorSetKHR(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
		uint32_t set, uint32_t write_count, const VkWriteDescriptorSet *writes)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active && bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS)
			VkModsPushDescriptors(cmd, layout, set);
	}
	next_CmdPushDescriptorSetKHR(cmd)(cmd, bind_point, layout, set, write_count, writes);
}

static void VKAPI_CALL Hooked_vkCmdPushDescriptorSetWithTemplateKHR(VkCommandBuffer cmd, VkDescriptorUpdateTemplate update_template,
		VkPipelineLayout layout, uint32_t set, const void *data)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active)
			VkModsPushDescriptorsWithTemplate(cmd, update_template, layout, set);
	}
	next_CmdPushDescriptorSetWithTemplateKHR(cmd)(cmd, update_template, layout, set, data);
}

static void VKAPI_CALL Hooked_vkCmdPushDescriptorSet2KHR(VkCommandBuffer cmd, const VkPushDescriptorSetInfoKHR *info)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active && info && (info->stageFlags & VK_MODS_GRAPHICS_STAGES))
			VkModsPushDescriptors(cmd, info->layout, info->set);
	}
	next_CmdPushDescriptorSet2KHR(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdPushDescriptorSetWithTemplate2KHR(VkCommandBuffer cmd,
		const VkPushDescriptorSetWithTemplateInfoKHR *info)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active && info)
			VkModsPushDescriptorsWithTemplate(cmd, info->descriptorUpdateTemplate, info->layout, info->set);
	}
	next_CmdPushDescriptorSetWithTemplate2KHR(cmd)(cmd, info);
}

static void VKAPI_CALL Hooked_vkCmdBindShadersEXT(VkCommandBuffer cmd, uint32_t count, const VkShaderStageFlagBits *stages,
		const VkShaderEXT *shaders)
{
	{
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_RECORD);

		if (vk_mods_active)
			VkModsBindShaders(cmd, count, stages);
	}
	next_CmdBindShadersEXT(cmd)(cmd, count, stages, shaders);
}

static void VKAPI_CALL Hooked_vkCmdDraw(VkCommandBuffer cmd, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance)
{
	PFN_vkCmdDraw next = next_CmdDraw(cmd);

	if (vk_dump_active)
		VkDumpDraw(cmd, "draw", vertices, instances, first_vertex, 0);
	if (vk_mods_active && VkModsDraw(cmd, false, vertices, instances, first_vertex, 0, first_instance, next, NULL))
		return;
	next(cmd, vertices, instances, first_vertex, first_instance);
}

static void VKAPI_CALL Hooked_vkCmdDrawIndexed(VkCommandBuffer cmd, uint32_t indices, uint32_t instances, uint32_t first_index,
		int32_t vertex_offset, uint32_t first_instance)
{
	PFN_vkCmdDrawIndexed next = next_CmdDrawIndexed(cmd);

	if (vk_dump_active)
		VkDumpDraw(cmd, "indexed", indices, instances, first_index, vertex_offset);
	if (vk_mods_active && VkModsDraw(cmd, true, indices, instances, first_index, vertex_offset, first_instance, NULL, next))
		return;
	next(cmd, indices, instances, first_index, vertex_offset, first_instance);
}

static void VKAPI_CALL Hooked_vkCmdDrawIndirect(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, uint32_t draws, uint32_t stride)
{
	if (vk_mods_active && draws)
		VkModsRecordDraws(cmd, draws);
	if (vk_dump_active)
		VkDumpDraw(cmd, "indirect", 0, draws, 0, 0);
	next_CmdDrawIndirect(cmd)(cmd, buffer, offset, draws, stride);
}

static void VKAPI_CALL Hooked_vkCmdDrawIndexedIndirect(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, uint32_t draws, uint32_t stride)
{
	if (vk_mods_active && draws)
		VkModsRecordDraws(cmd, draws);
	if (vk_dump_active)
		VkDumpDraw(cmd, "indexed_indirect", 0, draws, 0, 0);
	next_CmdDrawIndexedIndirect(cmd)(cmd, buffer, offset, draws, stride);
}

// The GPU decides how many of max_draws are drawn
static void VKAPI_CALL Hooked_vkCmdDrawIndirectCount(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset,
		VkBuffer count_buffer, VkDeviceSize count_offset, uint32_t max_draws, uint32_t stride)
{
	if (vk_mods_active && max_draws)
		VkModsRecordDraws(cmd, max_draws);
	next_CmdDrawIndirectCount(cmd)(cmd, buffer, offset, count_buffer, count_offset, max_draws, stride);
}

static void VKAPI_CALL Hooked_vkCmdDrawIndexedIndirectCount(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset,
		VkBuffer count_buffer, VkDeviceSize count_offset, uint32_t max_draws, uint32_t stride)
{
	if (vk_mods_active && max_draws)
		VkModsRecordDraws(cmd, max_draws);
	next_CmdDrawIndexedIndirectCount(cmd)(cmd, buffer, offset, count_buffer, count_offset, max_draws, stride);
}

static void VKAPI_CALL Hooked_vkCmdDispatch(VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z)
{
	if (vk_dump_active)
		VkDumpDraw(cmd, "dispatch", x, y, z, 0);
	next_CmdDispatch(cmd)(cmd, x, y, z);
}

// Whether a submission can be given a fence of the D3D12 device to wait for:
// one batch, the command buffers of which are then all that waits, and no
// values for its semaphores yet, which would have to be put together with ours
static bool can_wait_for_fence(uint32_t count, const VkSubmitInfo *submits)
{
	const VkBaseInStructure *next;

	if (count != 1)
		return false;
	for (next = (const VkBaseInStructure*)submits->pNext; next; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO
		    || next->sType == VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR)
			return false;
	}
	return true;
}

static void dump_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence, unsigned shown, bool counted)
{
	VkFrameEvent event = { "submit", queue, shown, fence != VK_NULL_HANDLE, false, counted, count };
	const VkBaseInStructure *next;
	uint32_t i;

	for (i = 0; i < count; i++) {
		if (submits[i].waitSemaphoreCount && !event.first_wait)
			event.first_wait = submits[i].pWaitSemaphores[0];
		if (submits[i].signalSemaphoreCount && !event.first_signal)
			event.first_signal = submits[i].pSignalSemaphores[0];
		event.cbs += submits[i].commandBufferCount;
		event.waits += submits[i].waitSemaphoreCount;
		event.signals += submits[i].signalSemaphoreCount;
		for (next = (const VkBaseInStructure*)submits[i].pNext; next; next = next->pNext)
			event.timeline |= next->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
	}
	event.frame_no = G->frame_no;
	VkDumpFrameEvent(&event);
}

static inline VkResult check_lost(VkQueue queue, VkResult result)
{
	if (result == VK_ERROR_DEVICE_LOST && vk_mods_active)
		VkModsDeviceLost(queue);
	return result;
}

// What the submission had of draws the engine was shown, once the queue took it
static VkResult submitted(VkQueue queue, VkResult result, const std::vector<VkCommandBuffer> &shown_cmds)
{
	if (vk_mods_active) {
		VkDHashSubmitted(queue, result);
		VkModsIndexWritesSubmitted(result == VK_SUCCESS);
	}
	if (result == VK_SUCCESS && !shown_cmds.empty())
		VkModsSubmitted(queue, shown_cmds.data(), shown_cmds.size());
	return check_lost(queue, result);
}

static VkResult VKAPI_CALL Hooked_vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
	static thread_local std::vector<VkSemaphore> semaphores;
	static thread_local std::vector<VkPipelineStageFlags> stages;
	static thread_local std::vector<uint64_t> values, signals;
	static thread_local std::vector<VkCommandBuffer> shown_cmds;
	VkD3D12FenceSubmitInfoKHR fences = { VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR };
	VkSemaphore semaphore = VK_NULL_HANDLE;
	VkSubmitInfo waiting;
	UINT64 value = 0, needed = 0;
	unsigned shown = 0, render_draws = 0, draws;
	bool signals_present = false;
	uint32_t i, j;
	VkResult result;
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_SUBMIT);

	shown_cmds.clear();
	if (vk_mods_active) {
		for (i = 0; i < count; i++) {
			signals_present |= submits[i].signalSemaphoreCount != 0;
			for (j = 0; j < submits[i].commandBufferCount; j++) {
				VkModsIndexWritesSubmitting(submits[i].pCommandBuffers[j]);
				draws = VkModsCommandsShown(submits[i].pCommandBuffers[j], render_draws, needed);
				if (draws)
					shown_cmds.push_back(submits[i].pCommandBuffers[j]);
				shown += draws;
			}
		}
	}
	if (vk_mods_active)
		semaphore = VkModsBeforeSubmit(queue, can_wait_for_fence(count, submits) ? &value : NULL, !!shown, needed);
	const VkSubmitInfo *driver_submits = submits;
	if (semaphore) {
		waiting = *submits;
		semaphores.assign(submits->pWaitSemaphores, submits->pWaitSemaphores + submits->waitSemaphoreCount);
		stages.assign(submits->pWaitDstStageMask, submits->pWaitDstStageMask + submits->waitSemaphoreCount);
		values.assign(submits->waitSemaphoreCount, 0);
		signals.assign(submits->signalSemaphoreCount, 0);
		semaphores.push_back(semaphore);
		stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
		values.push_back(value);

		fences.pNext = submits->pNext;
		fences.waitSemaphoreValuesCount = (uint32_t)values.size();
		fences.pWaitSemaphoreValues = values.data();
		fences.signalSemaphoreValuesCount = (uint32_t)signals.size();
		fences.pSignalSemaphoreValues = signals.data();
		waiting.pNext = &fences;
		waiting.waitSemaphoreCount = (uint32_t)semaphores.size();
		waiting.pWaitSemaphores = semaphores.data();
		waiting.pWaitDstStageMask = stages.data();
		driver_submits = &waiting;
	}
	if (vk_mods_active && G->track_texture_subresources)
		driver_submits = VkDHashSubmit(queue, count, driver_submits);
	driver_submits = VkGpuTimingSubmit(queue, count, driver_submits);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_QueueSubmit(queue)(queue, count, driver_submits, fence);
	}
	bool counted = result == VK_SUCCESS && render_draws && VkModsFrameSubmitted(queue, render_draws, signals_present, shown != 0);
	if (vk_dump_active)
		dump_submit(queue, count, submits, fence, shown, counted);
	return submitted(queue, result, shown_cmds);
}

static VkResult VKAPI_CALL Hooked_vkQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	static thread_local std::vector<VkCommandBuffer> shown_cmds;
	VkFrameEvent event = { "submit2", queue, 0, fence != VK_NULL_HANDLE, true, false, count };
	unsigned draws, render_draws = 0;
	UINT64 needed = 0;
	bool signals_present = false;
	uint32_t i, j;
	VkResult result;
	Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_SUBMIT);

	shown_cmds.clear();
	if (vk_mods_active) {
		for (i = 0; i < count; i++) {
			signals_present |= submits[i].signalSemaphoreInfoCount != 0;
			for (j = 0; j < submits[i].commandBufferInfoCount; j++) {
				VkModsIndexWritesSubmitting(submits[i].pCommandBufferInfos[j].commandBuffer);
				draws = VkModsCommandsShown(submits[i].pCommandBufferInfos[j].commandBuffer, render_draws, needed);
				if (draws)
					shown_cmds.push_back(submits[i].pCommandBufferInfos[j].commandBuffer);
				event.shown += draws;
			}
		}
	}
	if (vk_dump_active) {
		for (i = 0; i < count; i++) {
			if (submits[i].waitSemaphoreInfoCount && !event.first_wait)
				event.first_wait = submits[i].pWaitSemaphoreInfos[0].semaphore;
			if (submits[i].signalSemaphoreInfoCount && !event.first_signal)
				event.first_signal = submits[i].pSignalSemaphoreInfos[0].semaphore;
			event.cbs += submits[i].commandBufferInfoCount;
			event.waits += submits[i].waitSemaphoreInfoCount;
			event.signals += submits[i].signalSemaphoreInfoCount;
		}
	}
	if (vk_mods_active)
		VkModsBeforeSubmit(queue, NULL, !!event.shown, needed);
	if (vk_mods_active && G->track_texture_subresources)
		submits = VkDHashSubmit2(queue, count, submits);
	submits = VkGpuTimingSubmit2(queue, count, submits);
	{
		Profiling::Spike::Scope::Paused driver(spike);
		result = next_QueueSubmit2(queue)(queue, count, submits, fence);
	}
	event.counted = result == VK_SUCCESS && render_draws && VkModsFrameSubmitted(queue, render_draws, signals_present, event.shown != 0);
	if (vk_dump_active) {
		event.frame_no = G->frame_no;
		VkDumpFrameEvent(&event);
	}
	return submitted(queue, result, shown_cmds);
}

static VkResult VKAPI_CALL Hooked_vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info)
{
	InterlockedIncrement((volatile LONG*)&vk_frame);
	if (vk_dump_active) {
		VkFrameEvent event = { "present", queue, 0, false, false, false, info->swapchainCount, 0, info->waitSemaphoreCount };
		const VkBaseInStructure *next;

		if (info->waitSemaphoreCount)
			event.first_wait = info->pWaitSemaphores[0];
		for (next = (const VkBaseInStructure*)info->pNext; next; next = next->pNext) {
			if (next->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR && ((const VkPresentIdKHR*)next)->pPresentIds)
				event.present_id = ((const VkPresentIdKHR*)next)->pPresentIds[0];
		}
		event.frame_no = G->frame_no;
		VkDumpFrameEvent(&event);
		VkDumpPresent();
	}
	if (vk_mods_active) {
		Profiling::Spike::Scope spike(Profiling::Spike::VK_GAME_PRESENT);
		VkModsPresent(queue);
		VkGpuTimingPresent(queue, G->frame_no);
	}
	return check_lost(queue, next_QueuePresentKHR(queue)(queue, info));
}

// -----------------------------------------------------------------------------

// A hook on an export of vulkan-1.dll. The loader can be unloaded and loaded
// again, at the same address or another, which takes the hooks with it, and
// whatever restores code that was changed can undo them.
struct ExportHook {
	const char *name;
	void **trampoline;
	void *hook;
	SIZE_T id;
	HINSTANCE module;
	BYTE *at;
	// Where the hook library put its jump, and what was there before,
	// which is how a hook that was undone is told apart
	BYTE *site;
	BYTE original[8];
	// Whether site was found
	bool patched;
};

static SRWLOCK export_hooks_lock = SRWLOCK_INIT;

static ExportHook device_export_hooks[] = {
#define X(name) { "vk" #name, (void**)&exports.name, (void*)Hooked_vk##name },
	VK_DEVICE_FUNCS(X)
#undef X
	// The Vulkan 1.4 names, which a loader that new exports
	{ "vkMapMemory2", (void**)&exports.MapMemory2KHR, (void*)Hooked_vkMapMemory2KHR },
	{ "vkUnmapMemory2", (void**)&exports.UnmapMemory2KHR, (void*)Hooked_vkUnmapMemory2KHR },
	{ "vkCmdBindIndexBuffer2", (void**)&exports.CmdBindIndexBuffer2KHR, (void*)Hooked_vkCmdBindIndexBuffer2KHR },
	{ "vkCmdBindDescriptorSets2", (void**)&exports.CmdBindDescriptorSets2KHR, (void*)Hooked_vkCmdBindDescriptorSets2KHR },
	{ "vkCmdPushDescriptorSet", (void**)&exports.CmdPushDescriptorSetKHR, (void*)Hooked_vkCmdPushDescriptorSetKHR },
	{ "vkCmdPushDescriptorSetWithTemplate", (void**)&exports.CmdPushDescriptorSetWithTemplateKHR,
		(void*)Hooked_vkCmdPushDescriptorSetWithTemplateKHR },
	{ "vkCmdPushDescriptorSet2", (void**)&exports.CmdPushDescriptorSet2KHR, (void*)Hooked_vkCmdPushDescriptorSet2KHR },
	{ "vkCmdPushDescriptorSetWithTemplate2", (void**)&exports.CmdPushDescriptorSetWithTemplate2KHR,
		(void*)Hooked_vkCmdPushDescriptorSetWithTemplate2KHR },
};
static bool device_exports_wanted;

// Where vulkan-1.dll was when its exports were last hooked, and how many
// times it was unloaded from there, as the loader of Windows tells
static void *volatile hooked_vulkan;
static volatile LONG vulkan_unloads;
static LONG vulkan_unloads_seen;

struct DllNotificationData {
	ULONG flags;
	const void *full_name;
	const void *base_name;
	void *base;
	ULONG size;
};
typedef VOID (CALLBACK *DllNotification)(ULONG reason, const DllNotificationData *data, void *context);
typedef LONG (NTAPI *LdrRegisterDllNotificationFunc)(ULONG flags, DllNotification notification, void *context, void **cookie);
typedef LONG (NTAPI *LdrUnregisterDllNotificationFunc)(void *cookie);
static const ULONG LDR_DLL_NOTIFICATION_REASON_UNLOADED = 2;

// With the loader lock held, so nothing that takes export_hooks_lock
static VOID CALLBACK dll_notification(ULONG reason, const DllNotificationData *data, void *context)
{
	if (reason == LDR_DLL_NOTIFICATION_REASON_UNLOADED && data && data->base && data->base == hooked_vulkan)
		InterlockedIncrement(&vulkan_unloads);
}

static bool watching_unloads;
static void *unloads_cookie;

// With export_hooks_lock held
static void watch_unloads()
{
	LdrRegisterDllNotificationFunc register_notification;

	if (watching_unloads)
		return;
	watching_unloads = true;
	register_notification = (LdrRegisterDllNotificationFunc)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification");
	if (!register_notification || register_notification(0, dll_notification, NULL, &unloads_cookie) < 0) {
		unloads_cookie = NULL;
		VkLogInfo("*** Unable to tell when vulkan-1.dll is unloaded, taking the hooks of its exports with it\n");
	}
}

// Without export_hooks_lock: a thread ended at exit may have left it held
void VkUnwatchUnloads()
{
	LdrUnregisterDllNotificationFunc unregister_notification;
	void *cookie = InterlockedExchangePointer(&unloads_cookie, NULL);

	unregister_notification = (LdrUnregisterDllNotificationFunc)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrUnregisterDllNotification");
	if (cookie && unregister_notification)
		unregister_notification(cookie);
}

// With export_hooks_lock held. Hooks the loader took with it are only taken
// out of the hook library's list: the code they were in is gone.
static void forget_export_hooks(ExportHook *hooks, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (hooks[i].id)
			cHookMgr.RemoveHook(hooks[i].id, TRUE);
		hooks[i].id = 0;
		hooks[i].module = NULL;
		hooks[i].at = NULL;
	}
}

const int MAX_JUMPS = 8;

// The places a call to an export goes through: the export, and where the
// jumps it starts with lead within the module. Every export of the loader is
// a jump to its code, and the hook library skips such jumps, so its hook is
// at one of these, found by which one hooking changed.
static int jump_chain(HINSTANCE module, BYTE *at, BYTE **chain)
{
	IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER*)module;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS*)((BYTE*)module + dos->e_lfanew);
	BYTE *start = (BYTE*)module, *end = start + nt->OptionalHeader.SizeOfImage;
	BYTE *next;
	int count = 0;

	chain[count++] = at;
	while (count < MAX_JUMPS) {
		if (at[0] == 0xE9)
			next = at + 5 + *(INT32*)(at + 1);
		else if (at[0] == 0xEB)
			next = at + 2 + *(INT8*)(at + 1);
		else
			break;
		if (next < start || next + sizeof(ExportHook::original) > end)
			break;
		chain[count++] = at = next;
	}
	return count;
}

// With export_hooks_lock held. The exports not hooked yet, or no longer, are
// hooked. unloaded_from is where vulkan-1.dll was before it was unloaded.
static void refresh_export_hooks(HINSTANCE vulkan, ExportHook *hooks, size_t count, const char *what, void *unloaded_from)
{
	unsigned hooked = 0, moved = 0, restored = 0, failed = 0;
	BYTE *at, *chain[MAX_JUMPS], before[MAX_JUMPS][sizeof(ExportHook::original)];
	void *trampoline;
	int jumps, j;
	DWORD err;
	size_t i;

	for (i = 0; i < count; i++) {
		ExportHook *hook = &hooks[i];

		// Looked up only when the loader is somewhere else, as this is
		// done after every LoadLibraryExW
		at = hook->module == vulkan ? hook->at : NULL;
		if (!at)
			at = (BYTE*)NktHookLibHelpers::GetProcedureAddress(vulkan, hook->name);
		if (!at)
			continue;
		if (at == hook->at && !(hook->id && hook->patched && !memcmp(hook->site, hook->original, sizeof(hook->original))))
			continue;

		if (hook->at) {
			if (at != hook->at)
				moved++;
			else
				restored++;
		}
		if (hook->id)
			cHookMgr.RemoveHook(hook->id, TRUE);
		hook->id = 0;
		hook->module = vulkan;
		hook->at = at;
		jumps = jump_chain(vulkan, at, chain);
		for (j = 0; j < jumps; j++)
			memcpy(before[j], chain[j], sizeof(before[j]));
		// Threads already in the hook keep calling the trampoline they
		// have, which Hook() would set to NULL first and leave so if it
		// fails. The one of the hook removed above stays valid, as the hook
		// library never frees it. Not enabled before the new one is there.
		err = cHookMgr.Hook(&hook->id, &trampoline, at, hook->hook, NKTHOOKLIB_DontEnableHooks);
		if (err) {
			hook->id = 0;
			failed++;
			VkDumpNote("*** Failed to hook the export %s: 0x%x\n", hook->name, err);
			continue;
		}
		InterlockedExchangePointer(hook->trampoline, trampoline);
		cHookMgr.EnableHook(hook->id, TRUE);
		hook->patched = false;
		for (j = 0; j < jumps && !hook->patched; j++) {
			if (memcmp(chain[j], before[j], sizeof(before[j]))) {
				hook->site = chain[j];
				memcpy(hook->original, before[j], sizeof(hook->original));
				hook->patched = true;
			}
		}
		if (!hook->patched)
			VkLogInfo("*** The hook of %s is not within vulkan-1.dll, as when something else hooked it first, so it will not be noticed if it is undone\n", hook->name);
		hooked++;
	}

	if (!hooked && !failed)
		return;
	if (unloaded_from) {
		VkLogInfo("Hooked %u exports of vulkan-1.dll at %p again for %s, %u failed: it had been unloaded from %p\n",
			hooked, vulkan, what, failed, unloaded_from);
	} else if (moved || restored) {
		VkLogInfo("Hooked %u exports of vulkan-1.dll at %p again for %s, %u failed: %u had moved, %u were back to "
			"their code from before they were hooked\n", hooked, vulkan, what, failed, moved, restored);
	} else {
		VkLogInfo("Hooked %u exports of vulkan-1.dll at %p for %s, %u failed\n", hooked, vulkan, what, failed);
	}
}

static void hook_exports(HMODULE vulkan);

static void hook_device_exports()
{
	HMODULE vulkan;

	// Kept loaded while its code is looked at
	if (!GetModuleHandleExW(0, L"vulkan-1.dll", &vulkan))
		return;
	AcquireSRWLockExclusive(&export_hooks_lock);
	device_exports_wanted = true;
	hook_exports(vulkan);
	ReleaseSRWLockExclusive(&export_hooks_lock);
	FreeLibrary(vulkan);
}

// What the device has by the name, or the hooked export where that is what
// it answers with, as calling that would lead back to the hook
static PFN_vkVoidFunction by_core_name(PFN_vkGetDeviceProcAddr get, VkDevice device, HINSTANCE vulkan, const char *name, void *exported)
{
	PFN_vkVoidFunction found = get(device, name);

	if (exported && (void*)found == NktHookLibHelpers::GetProcedureAddress(vulkan, name))
		return (PFN_vkVoidFunction)exported;
	return found;
}

static void register_device(VkDevice device, VkPhysicalDevice physical_device, bool external_memory, bool external_semaphore)
{
	HINSTANCE vulkan = NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll");
	PFN_vkGetDeviceProcAddr get = fnOrigGetDeviceProcAddr;
	VkDispatch *slot = NULL;
	VkFuncs next;
	unsigned i;

	if (!get)
		get = (PFN_vkGetDeviceProcAddr)NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetDeviceProcAddr");
	if (!get)
		return;

	// For a few functions the loader has work of its own to do and answers
	// with its export, which is hooked: going there would lead back here.
#define X(name) \
	next.name = (PFN_vk##name)get(device, "vk" #name); \
	if (exports.name && (void*)next.name == NktHookLibHelpers::GetProcedureAddress(vulkan, "vk" #name)) \
		next.name = exports.name;
	VK_DEVICE_FUNCS(X)
#undef X
	// A Vulkan 1.4 device may have them by these names only
	if (!next.MapMemory2KHR) {
		next.MapMemory2KHR = (PFN_vkMapMemory2KHR)get(device, "vkMapMemory2");
		if (exports.MapMemory2KHR && (void*)next.MapMemory2KHR == NktHookLibHelpers::GetProcedureAddress(vulkan, "vkMapMemory2"))
			next.MapMemory2KHR = exports.MapMemory2KHR;
	}
	if (!next.UnmapMemory2KHR) {
		next.UnmapMemory2KHR = (PFN_vkUnmapMemory2KHR)get(device, "vkUnmapMemory2");
		if (exports.UnmapMemory2KHR && (void*)next.UnmapMemory2KHR == NktHookLibHelpers::GetProcedureAddress(vulkan, "vkUnmapMemory2"))
			next.UnmapMemory2KHR = exports.UnmapMemory2KHR;
	}
	// And a device from before Vulkan 1.3 by the name of their extension only
	if (!next.QueueSubmit2)
		next.QueueSubmit2 = (PFN_vkQueueSubmit2)get(device, "vkQueueSubmit2KHR");
	if (!next.CmdCopyBuffer2)
		next.CmdCopyBuffer2 = (PFN_vkCmdCopyBuffer2)get(device, "vkCmdCopyBuffer2KHR");
	if (!next.CmdPipelineBarrier2)
		next.CmdPipelineBarrier2 = (PFN_vkCmdPipelineBarrier2)get(device, "vkCmdPipelineBarrier2KHR");
	if (!next.CmdWaitEvents2)
		next.CmdWaitEvents2 = (PFN_vkCmdWaitEvents2)get(device, "vkCmdWaitEvents2KHR");
	if (!next.CmdCopyBufferToImage2)
		next.CmdCopyBufferToImage2 = (PFN_vkCmdCopyBufferToImage2)get(device, "vkCmdCopyBufferToImage2KHR");
	if (!next.CmdBlitImage2)
		next.CmdBlitImage2 = (PFN_vkCmdBlitImage2)get(device, "vkCmdBlitImage2KHR");
	if (!next.CmdResolveImage2)
		next.CmdResolveImage2 = (PFN_vkCmdResolveImage2)get(device, "vkCmdResolveImage2KHR");
	if (!next.CmdCopyImage2)
		next.CmdCopyImage2 = (PFN_vkCmdCopyImage2)get(device, "vkCmdCopyImage2KHR");
	if (!next.CmdBindVertexBuffers2)
		next.CmdBindVertexBuffers2 = (PFN_vkCmdBindVertexBuffers2)get(device, "vkCmdBindVertexBuffers2EXT");
	// And these by their Vulkan 1.4 names
	if (!next.CmdBindIndexBuffer2KHR)
		next.CmdBindIndexBuffer2KHR = (PFN_vkCmdBindIndexBuffer2KHR)by_core_name(get, device, vulkan,
			"vkCmdBindIndexBuffer2", (void*)exports.CmdBindIndexBuffer2KHR);
	if (!next.CmdBindDescriptorSets2KHR)
		next.CmdBindDescriptorSets2KHR = (PFN_vkCmdBindDescriptorSets2KHR)by_core_name(get, device, vulkan,
			"vkCmdBindDescriptorSets2", (void*)exports.CmdBindDescriptorSets2KHR);
	if (!next.CmdPushDescriptorSetKHR)
		next.CmdPushDescriptorSetKHR = (PFN_vkCmdPushDescriptorSetKHR)by_core_name(get, device, vulkan,
			"vkCmdPushDescriptorSet", (void*)exports.CmdPushDescriptorSetKHR);
	if (!next.CmdPushDescriptorSetWithTemplateKHR)
		next.CmdPushDescriptorSetWithTemplateKHR = (PFN_vkCmdPushDescriptorSetWithTemplateKHR)by_core_name(get, device, vulkan,
			"vkCmdPushDescriptorSetWithTemplate", (void*)exports.CmdPushDescriptorSetWithTemplateKHR);
	if (!next.CmdPushDescriptorSet2KHR)
		next.CmdPushDescriptorSet2KHR = (PFN_vkCmdPushDescriptorSet2KHR)by_core_name(get, device, vulkan,
			"vkCmdPushDescriptorSet2", (void*)exports.CmdPushDescriptorSet2KHR);
	if (!next.CmdPushDescriptorSetWithTemplate2KHR)
		next.CmdPushDescriptorSetWithTemplate2KHR = (PFN_vkCmdPushDescriptorSetWithTemplate2KHR)by_core_name(get, device, vulkan,
			"vkCmdPushDescriptorSetWithTemplate2", (void*)exports.CmdPushDescriptorSetWithTemplate2KHR);
	// Before Vulkan 1.2
	if (!next.CmdDrawIndirectCount)
		next.CmdDrawIndirectCount = (PFN_vkCmdDrawIndirectCount)get(device, "vkCmdDrawIndirectCountKHR");
	if (!next.CmdDrawIndirectCount)
		next.CmdDrawIndirectCount = (PFN_vkCmdDrawIndirectCount)get(device, "vkCmdDrawIndirectCountAMD");
	if (!next.CmdDrawIndexedIndirectCount)
		next.CmdDrawIndexedIndirectCount = (PFN_vkCmdDrawIndexedIndirectCount)get(device, "vkCmdDrawIndexedIndirectCountKHR");
	if (!next.CmdDrawIndexedIndirectCount)
		next.CmdDrawIndexedIndirectCount = (PFN_vkCmdDrawIndexedIndirectCount)get(device, "vkCmdDrawIndexedIndirectCountAMD");
	PFN_vkSetLatencyMarkerNV set_latency_marker = (PFN_vkSetLatencyMarkerNV)get(device, "vkSetLatencyMarkerNV");

	AcquireSRWLockExclusive(&dispatch_lock);

	for (i = 0; i < ARRAYSIZE(dispatch_tables) && !slot; i++) {
		if (!dispatch_tables[i].key)
			slot = &dispatch_tables[i];
	}
	if (slot) {
		slot->device = device;
		slot->next = next;
		slot->next_set_latency_marker = set_latency_marker;
		MemoryBarrier();
		// Whoever looks for it finds it complete
		slot->key = *(void**)device;
	}

	ReleaseSRWLockExclusive(&dispatch_lock);

	if (!slot)
		VkDumpNote("*** Too many Vulkan devices, calls of %p are only seen where they go through the exports\n", device);

	if (slot && vk_mods_active) {
		VkModsApi api = {};

		api.GetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)
			NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceMemoryProperties");
		api.GetBufferMemoryRequirements = (PFN_vkGetBufferMemoryRequirements)get(device, "vkGetBufferMemoryRequirements");
		api.AllocateMemory = next.AllocateMemory;
		api.CreateBuffer = next.CreateBuffer;
		api.DestroyBuffer = next.DestroyBuffer;
		api.BindBufferMemory = next.BindBufferMemory;
		api.MapMemory = next.MapMemory;
		api.UnmapMemory = next.UnmapMemory;
		api.FreeMemory = next.FreeMemory;
		api.CreateGraphicsPipelines = next.CreateGraphicsPipelines;
		api.DestroyPipeline = next.DestroyPipeline;
		api.CmdBindPipeline = next.CmdBindPipeline;
		api.CmdBindVertexBuffers = next.CmdBindVertexBuffers;
		api.CmdBindIndexBuffer = next.CmdBindIndexBuffer;
		api.CreateDescriptorPool = (PFN_vkCreateDescriptorPool)get(device, "vkCreateDescriptorPool");
		api.DestroyDescriptorPool = (PFN_vkDestroyDescriptorPool)get(device, "vkDestroyDescriptorPool");
		api.AllocateDescriptorSets = next.AllocateDescriptorSets;
		api.UpdateDescriptorSets = next.UpdateDescriptorSets;
		api.CmdBindDescriptorSets = next.CmdBindDescriptorSets;
		api.CreateImage = (PFN_vkCreateImage)get(device, "vkCreateImage");
		api.DestroyImage = (PFN_vkDestroyImage)get(device, "vkDestroyImage");
		api.GetImageMemoryRequirements = (PFN_vkGetImageMemoryRequirements)get(device, "vkGetImageMemoryRequirements");
		api.BindImageMemory = (PFN_vkBindImageMemory)get(device, "vkBindImageMemory");
		api.CreateImageView = (PFN_vkCreateImageView)get(device, "vkCreateImageView");
		api.DestroyImageView = (PFN_vkDestroyImageView)get(device, "vkDestroyImageView");
		api.CreateCommandPool = (PFN_vkCreateCommandPool)get(device, "vkCreateCommandPool");
		api.DestroyCommandPool = next.DestroyCommandPool;
		api.AllocateCommandBuffers = next.AllocateCommandBuffers;
		api.FreeCommandBuffers = next.FreeCommandBuffers;
		api.BeginCommandBuffer = next.BeginCommandBuffer;
		api.EndCommandBuffer = (PFN_vkEndCommandBuffer)get(device, "vkEndCommandBuffer");
		api.CmdPipelineBarrier = next.CmdPipelineBarrier;
		api.CmdCopyBufferToImage = (PFN_vkCmdCopyBufferToImage)get(device, "vkCmdCopyBufferToImage");
		api.CmdFillBuffer = (PFN_vkCmdFillBuffer)get(device, "vkCmdFillBuffer");
		api.QueueSubmit = next.QueueSubmit;
		api.CreateSemaphore = (PFN_vkCreateSemaphore)get(device, "vkCreateSemaphore");
		api.DestroySemaphore = (PFN_vkDestroySemaphore)get(device, "vkDestroySemaphore");
		api.CmdDraw = next.CmdDraw;
		api.CmdDrawIndexed = next.CmdDrawIndexed;
		api.CreateFence = (PFN_vkCreateFence)get(device, "vkCreateFence");
		api.DestroyFence = (PFN_vkDestroyFence)get(device, "vkDestroyFence");
		api.GetFenceStatus = (PFN_vkGetFenceStatus)get(device, "vkGetFenceStatus");
		api.ResetFences = (PFN_vkResetFences)get(device, "vkResetFences");
		api.GetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)
			NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceProperties");
		api.CreateShaderModule = next.CreateShaderModule;
		api.DestroyShaderModule = next.DestroyShaderModule;
		api.CreatePipelineLayout = next.CreatePipelineLayout;
		api.DestroyPipelineLayout = next.DestroyPipelineLayout;
		api.CreateDescriptorSetLayout = next.CreateDescriptorSetLayout;
		api.DestroyDescriptorSetLayout = next.DestroyDescriptorSetLayout;
		api.CreateSampler = (PFN_vkCreateSampler)get(device, "vkCreateSampler");
		api.DestroySampler = (PFN_vkDestroySampler)get(device, "vkDestroySampler");
		VkModsDevice(device, physical_device, &api, !external_memory ? NULL
			: (PFN_vkGetMemoryWin32HandlePropertiesKHR)get(device, "vkGetMemoryWin32HandlePropertiesKHR"),
			!external_semaphore ? NULL
			: (PFN_vkImportSemaphoreWin32HandleKHR)get(device, "vkImportSemaphoreWin32HandleKHR"));

		VkGpuTimingApi timing = {};
		timing.GetPhysicalDeviceProperties = api.GetPhysicalDeviceProperties;
		timing.GetPhysicalDeviceQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)
			NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceQueueFamilyProperties");
		VkDHashDevice(device, physical_device, api, timing.GetPhysicalDeviceQueueFamilyProperties,
			(PFN_vkGetPhysicalDeviceFormatProperties)NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceFormatProperties"),
			next.CreateComputePipelines,
			next.CmdDispatch, (PFN_vkCmdPushConstants)get(device, "vkCmdPushConstants"));
		timing.CreateQueryPool = (PFN_vkCreateQueryPool)get(device, "vkCreateQueryPool");
		timing.DestroyQueryPool = (PFN_vkDestroyQueryPool)get(device, "vkDestroyQueryPool");
		timing.GetQueryPoolResults = (PFN_vkGetQueryPoolResults)get(device, "vkGetQueryPoolResults");
		timing.CreateCommandPool = api.CreateCommandPool;
		timing.DestroyCommandPool = api.DestroyCommandPool;
		timing.AllocateCommandBuffers = api.AllocateCommandBuffers;
		timing.BeginCommandBuffer = api.BeginCommandBuffer;
		timing.EndCommandBuffer = api.EndCommandBuffer;
		timing.CmdResetQueryPool = (PFN_vkCmdResetQueryPool)get(device, "vkCmdResetQueryPool");
		timing.CmdWriteTimestamp = (PFN_vkCmdWriteTimestamp)get(device, "vkCmdWriteTimestamp");
		VkGpuTimingDevice(device, physical_device, &timing);
	}
}

static VkBool32 VKAPI_CALL address_bound(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
		const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
	const VkBaseInStructure *next;

	if (!(types & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT) || !data)
		return VK_FALSE;
	for (next = (const VkBaseInStructure*)data->pNext; next; next = next->pNext) {
		if (next->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
			continue;
		const VkDeviceAddressBindingCallbackDataEXT *binding = (const VkDeviceAddressBindingCallbackDataEXT*)next;
		VkModsAddressBinding(binding->bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT, binding->baseAddress,
			binding->size, data->objectCount ? data->pObjects[0].objectType : VK_OBJECT_TYPE_UNKNOWN,
			data->objectCount ? data->pObjects[0].objectHandle : 0);
		break;
	}
	return VK_FALSE;
}

// With vulkan and vk_dump_hashes the instance gets VK_EXT_debug_utils and a
// messenger of ours, which is how the device tells what its GPU addresses are
// bound to (VkModsAddressBinding). Failing that it is made as the game asks.
static VkResult VKAPI_CALL Hooked_vkCreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator,
		VkInstance *instance)
{
	HINSTANCE vulkan = NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll");
	PFN_vkEnumerateInstanceExtensionProperties enumerate = (PFN_vkEnumerateInstanceExtensionProperties)
		NktHookLibHelpers::GetProcedureAddress(vulkan, "vkEnumerateInstanceExtensionProperties");
	PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetInstanceProcAddr");
	VkDebugUtilsMessengerCreateInfoEXT messenger_info = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
	PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
	VkDebugUtilsMessengerEXT messenger;
	std::vector<VkExtensionProperties> available;
	std::vector<const char*> names;
	VkInstanceCreateInfo extended;
	bool asked = false, has = false;
	uint32_t count = 0;
	VkResult result;

	InitCommon();
	VkLogInfo("vkCreateInstance, %u extensions\n", info ? info->enabledExtensionCount : 0);
	if (!info || !mods_enabled() || !G->vk_dump_hashes || !enumerate || !get)
		return fnOrigCreateInstance(info, allocator, instance);

	names.assign(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
	for (const char *name : names)
		asked |= !strcmp(name, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	if (!asked && enumerate(NULL, &count, NULL) == VK_SUCCESS) {
		available.resize(count);
		if (enumerate(NULL, &count, available.data()) < VK_SUCCESS)
			count = 0;
		available.resize(count);
		for (const VkExtensionProperties &extension : available)
			has |= !strcmp(extension.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		if (!has)
			return fnOrigCreateInstance(info, allocator, instance);
		names.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}
	extended = *info;
	extended.enabledExtensionCount = (uint32_t)names.size();
	extended.ppEnabledExtensionNames = names.data();
	result = fnOrigCreateInstance(&extended, allocator, instance);
	if (result != VK_SUCCESS)
		return fnOrigCreateInstance(info, allocator, instance);

	create_messenger = (PFN_vkCreateDebugUtilsMessengerEXT)get(*instance, "vkCreateDebugUtilsMessengerEXT");
	messenger_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT;
	messenger_info.pfnUserCallback = address_bound;
	// Kept for as long as the instance is
	if (create_messenger && create_messenger(*instance, &messenger_info, NULL, &messenger) == VK_SUCCESS)
		binding_messenger = true;
	return result;
}

static bool writable(const void *at, size_t bytes)
{
	const DWORD writes = PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
	MEMORY_BASIC_INFORMATION memory;

	if (!VirtualQuery(at, &memory, sizeof(memory)) || memory.State != MEM_COMMIT
	    || !(memory.Protect & writes) || (memory.Protect & PAGE_GUARD))
		return false;
	return (const BYTE*)at + bytes <= (const BYTE*)memory.BaseAddress + memory.RegionSize;
}

// What makes a device with the game's create info: with what lets
// VkModsDeviceLost say where the GPU was, as far as the driver has that, if
// diagnose is set, and failing that as given
static VkResult create_diagnosed(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDevice *device, bool diagnose, bool *fault, bool *checkpoints, bool *bindings)
{
	HINSTANCE vulkan = NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll");
	PFN_vkEnumerateDeviceExtensionProperties enumerate = (PFN_vkEnumerateDeviceExtensionProperties)
		NktHookLibHelpers::GetProcedureAddress(vulkan, "vkEnumerateDeviceExtensionProperties");
	PFN_vkGetPhysicalDeviceFeatures2 get_features = (PFN_vkGetPhysicalDeviceFeatures2)
		NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceFeatures2");
	VkPhysicalDeviceFaultFeaturesEXT fault_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
	VkPhysicalDeviceAddressBindingReportFeaturesEXT binding_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT };
	VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	std::vector<VkExtensionProperties> available;
	std::vector<const char*> names;
	VkDeviceCreateInfo diagnosing;
	const VkBaseInStructure *next;
	bool has_fault = false, has_checkpoints = false, has_bindings = false;
	uint32_t count = 0;
	VkResult result;

	*fault = *checkpoints = *bindings = false;
	if (!diagnose || !enumerate || !get_features || enumerate(physical_device, NULL, &count, NULL) != VK_SUCCESS)
		return fnOrigCreateDevice(physical_device, info, allocator, device);

	available.resize(count);
	if (enumerate(physical_device, NULL, &count, available.data()) < VK_SUCCESS)
		count = 0;
	available.resize(count);
	for (const VkExtensionProperties &extension : available) {
		has_fault |= !strcmp(extension.extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		has_checkpoints |= !strcmp(extension.extensionName, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
		has_bindings |= !strcmp(extension.extensionName, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
	}
	// Reported to a messenger of the instance, which there has to be
	has_bindings &= binding_messenger;
	// What the game turns on itself is left as it has it
	names.assign(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
	for (const char *name : names) {
		if (!strcmp(name, VK_EXT_DEVICE_FAULT_EXTENSION_NAME))
			has_fault = false;
		if (!strcmp(name, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME))
			has_checkpoints = false;
		if (!strcmp(name, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME))
			has_bindings = false;
	}
	for (next = (const VkBaseInStructure*)info->pNext; next; next = next->pNext) {
		has_fault &= next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT;
		has_bindings &= next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT;
	}
	if (has_fault || has_bindings) {
		features.pNext = &fault_features;
		fault_features.pNext = &binding_features;
		get_features(physical_device, &features);
		has_fault &= !!fault_features.deviceFault;
		has_bindings &= !!binding_features.reportAddressBinding;
	}
	if (!has_fault && !has_checkpoints && !has_bindings)
		return fnOrigCreateDevice(physical_device, info, allocator, device);

	diagnosing = *info;
	if (has_fault) {
		names.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		fault_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
		fault_features.deviceFault = VK_TRUE;
		fault_features.pNext = (void*)diagnosing.pNext;
		diagnosing.pNext = &fault_features;
	}
	if (has_bindings) {
		names.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
		binding_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT };
		binding_features.reportAddressBinding = VK_TRUE;
		binding_features.pNext = (void*)diagnosing.pNext;
		diagnosing.pNext = &binding_features;
	}
	if (has_checkpoints)
		names.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
	diagnosing.enabledExtensionCount = (uint32_t)names.size();
	diagnosing.ppEnabledExtensionNames = names.data();

	result = fnOrigCreateDevice(physical_device, &diagnosing, allocator, device);
	if (result == VK_SUCCESS) {
		*fault = has_fault;
		*checkpoints = has_checkpoints;
		*bindings = has_bindings;
		return result;
	}
	VkLogInfo("vkCreateDevice failed with %d once diagnostics were added, made without\n", result);
	return fnOrigCreateDevice(physical_device, info, allocator, device);
}

// Extended rendering needs robustBufferAccess for Vulkan mod buffers.
// D3D11 reads a buffer past its end as zeros, and mods are made for that: a
// bone index past the skeleton a mod put together, constants read further
// than a mod's buffer holds. Vulkan leaves such a read to whatever memory is
// there, and where there is none the device is lost; robustBufferAccess keeps
// it within the buffer. A driver that will not make it so makes it as asked.
// A shader the ShaderRegex sections patch may be given textures the mod has
// not set, which D3D11 reads as zeros and as having no size. The nullDescriptor
// of VK_EXT_robustness2 is how Vulkan has that. Turned on where the driver has
// it for as long as the call takes, and the device is made without it if it
// cannot be made with it.
static VkResult create_with_null_descriptor(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDevice *device, bool diagnose, bool *null_descriptor,
		bool *fault, bool *checkpoints, bool *bindings)
{
	HINSTANCE vulkan = NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll");
	PFN_vkEnumerateDeviceExtensionProperties enumerate = (PFN_vkEnumerateDeviceExtensionProperties)
		NktHookLibHelpers::GetProcedureAddress(vulkan, "vkEnumerateDeviceExtensionProperties");
	PFN_vkGetPhysicalDeviceFeatures2 get_features = (PFN_vkGetPhysicalDeviceFeatures2)
		NktHookLibHelpers::GetProcedureAddress(vulkan, "vkGetPhysicalDeviceFeatures2");
	VkPhysicalDeviceRobustness2FeaturesEXT supported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
	VkPhysicalDeviceRobustness2FeaturesEXT ours = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
	VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	VkPhysicalDeviceRobustness2FeaturesEXT *chained = NULL;
	std::vector<VkExtensionProperties> available;
	std::vector<const char*> names;
	VkDeviceCreateInfo null_info = *info;
	bool has_extension = false, enabled = false;
	VkBaseOutStructure *next;
	uint32_t count = 0;
	VkResult result;

	*null_descriptor = false;
	for (next = (VkBaseOutStructure*)info->pNext; next && !chained; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)
			chained = (VkPhysicalDeviceRobustness2FeaturesEXT*)next;
	}
	names.assign(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
	for (const char *name : names)
		enabled |= !strcmp(name, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
	if (enabled && chained && chained->nullDescriptor) {
		*null_descriptor = true;
		return create_diagnosed(physical_device, info, allocator, device, diagnose, fault, checkpoints, bindings);
	}

	if (enumerate && get_features && enumerate(physical_device, NULL, &count, NULL) == VK_SUCCESS) {
		available.resize(count);
		if (enumerate(physical_device, NULL, &count, available.data()) < VK_SUCCESS)
			count = 0;
		available.resize(count);
		for (const VkExtensionProperties &extension : available)
			has_extension |= !strcmp(extension.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
	}
	if (has_extension) {
		features.pNext = &supported;
		get_features(physical_device, &features);
	}
	if (!supported.nullDescriptor || (chained && !writable(&chained->nullDescriptor, sizeof(VkBool32))))
		return create_diagnosed(physical_device, info, allocator, device, diagnose, fault, checkpoints, bindings);

	if (!enabled) {
		names.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
		null_info.enabledExtensionCount = (uint32_t)names.size();
		null_info.ppEnabledExtensionNames = names.data();
	}
	if (chained) {
		chained->nullDescriptor = VK_TRUE;
	} else {
		ours.nullDescriptor = VK_TRUE;
		ours.pNext = (void*)null_info.pNext;
		null_info.pNext = &ours;
	}
	result = create_diagnosed(physical_device, &null_info, allocator, device, diagnose, fault, checkpoints, bindings);
	if (chained)
		chained->nullDescriptor = VK_FALSE;
	if (result == VK_SUCCESS) {
		*null_descriptor = true;
		return result;
	}
	VkLogInfo("vkCreateDevice failed with %d with the nullDescriptor of VK_EXT_robustness2, made without\n", result);
	return create_diagnosed(physical_device, info, allocator, device, diagnose, fault, checkpoints, bindings);
}

static VkResult create_device(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDevice *device, bool mods,
		bool *robust, bool *null_descriptor, bool *fault, bool *checkpoints, bool *bindings)
{
	PFN_vkGetPhysicalDeviceFeatures get_features = (PFN_vkGetPhysicalDeviceFeatures)NktHookLibHelpers::GetProcedureAddress(
		NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll"), "vkGetPhysicalDeviceFeatures");
	VkPhysicalDeviceFeatures supported = {}, enabled = {};
	VkPhysicalDeviceFeatures2 *chained = NULL;
	VkDeviceCreateInfo robust_info;
	VkBaseOutStructure *next;
	bool diagnose;
	VkResult result;

	*robust = *null_descriptor = *fault = *checkpoints = *bindings = false;
	if (!info || !mods)
		return fnOrigCreateDevice(physical_device, info, allocator, device);
	diagnose = G->vk_dump_hashes;

	if (get_features)
		get_features(physical_device, &supported);
	robust_info = *info;
	if (info->pEnabledFeatures) {
		enabled = *info->pEnabledFeatures;
	} else {
		for (next = (VkBaseOutStructure*)info->pNext; next && !chained; next = next->pNext) {
			if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
				chained = (VkPhysicalDeviceFeatures2*)next;
		}
		if (chained)
			enabled = chained->features;
	}
	if (enabled.robustBufferAccess || !supported.robustBufferAccess
	    || (chained && !writable(&chained->features.robustBufferAccess, sizeof(VkBool32))))
		return create_with_null_descriptor(physical_device, info, allocator, device, diagnose, null_descriptor, fault, checkpoints, bindings);

	// The game's own features are only changed for as long as the call takes
	if (chained) {
		chained->features.robustBufferAccess = VK_TRUE;
	} else {
		enabled.robustBufferAccess = VK_TRUE;
		robust_info.pEnabledFeatures = &enabled;
	}
	result = create_with_null_descriptor(physical_device, &robust_info, allocator, device, diagnose, null_descriptor, fault, checkpoints, bindings);
	if (chained)
		chained->features.robustBufferAccess = VK_FALSE;
	if (result == VK_SUCCESS) {
		*robust = true;
		return result;
	}
	VkLogInfo("vkCreateDevice failed with %d with robustBufferAccess, made as the game asked\n", result);
	return create_with_null_descriptor(physical_device, info, allocator, device, diagnose, null_descriptor, fault, checkpoints, bindings);
}

static VkResult VKAPI_CALL Hooked_vkCreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo *info,
		const VkAllocationCallbacks *allocator, VkDevice *device)
{
	bool external_memory = false, external_semaphore = false, budget = false, robust, null_descriptor, fault, checkpoints, bindings;
	VkResult result;
	uint32_t i;

	InitCommon();
	bool mods = mods_enabled();
	result = create_device(physical_device, info, allocator, device, mods, &robust, &null_descriptor, &fault, &checkpoints, &bindings);
	if (result != VK_SUCCESS || !device || !*device)
		return result;

	if (!G->bIntendedTargetExe || (!mods && !G->vk_dump_hashes)) {
		VkLogInfo("vkCreateDevice = %p, left alone without extended rendering or vk_dump_hashes\n", *device);
		return result;
	}

	vk_dump_active = G->vk_dump_hashes;
	AcquireSRWLockExclusive(&retained_lock);
	if (mods && mods_enabled())
		vk_mods_active = true;
	ReleaseSRWLockExclusive(&retained_lock);
	hook_device_exports();
	for (i = 0; info && i < info->enabledExtensionCount; i++) {
		external_memory |= !strcmp(info->ppEnabledExtensionNames[i], VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
		external_semaphore |= !strcmp(info->ppEnabledExtensionNames[i], VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
		budget |= !strcmp(info->ppEnabledExtensionNames[i], VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
	}
	register_device(*device, physical_device, external_memory, external_semaphore);
	if (budget && vk_mods_active)
		VkModsMemoryBudget(*device);
	if (null_descriptor && vk_mods_active)
		VkModsNullDescriptor(*device);

	VkDumpNote("vkCreateDevice = %p, %u extensions\n", *device, info ? info->enabledExtensionCount : 0);
	for (i = 0; info && i < info->enabledExtensionCount; i++)
		VkDumpNote("  %s\n", info->ppEnabledExtensionNames[i]);
	if (robust)
		VkDumpNote("  with robustBufferAccess, which the game had not asked for: no read of a buffer goes past its end, as in D3D11\n");
	if (null_descriptor)
		VkDumpNote("  with the nullDescriptor of " VK_EXT_ROBUSTNESS_2_EXTENSION_NAME ": a texture a patched shader is given and the mod has not set reads as none\n");
	if (fault || checkpoints || bindings) {
		VkDumpNote("  and for telling where the GPU was if the device is lost:%s%s%s\n",
			fault ? " " VK_EXT_DEVICE_FAULT_EXTENSION_NAME : "",
			checkpoints ? " " VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME : "",
			bindings ? " " VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME : "");
	}
	if (vk_mods_active) {
		PFN_vkGetDeviceProcAddr get = fnOrigGetDeviceProcAddr ? fnOrigGetDeviceProcAddr : (PFN_vkGetDeviceProcAddr)
			NktHookLibHelpers::GetProcedureAddress(NktHookLibHelpers::GetModuleBaseAddress(L"vulkan-1.dll"), "vkGetDeviceProcAddr");

		if (get) {
			VkModsDiagnostics(*device,
				fault ? (PFN_vkGetDeviceFaultInfoEXT)get(*device, "vkGetDeviceFaultInfoEXT") : NULL,
				checkpoints ? (PFN_vkCmdSetCheckpointNV)get(*device, "vkCmdSetCheckpointNV") : NULL,
				checkpoints ? (PFN_vkGetQueueCheckpointDataNV)get(*device, "vkGetQueueCheckpointDataNV") : NULL);
		}
	}

	return result;
}

static void VKAPI_CALL Hooked_vkSetLatencyMarkerNV(VkDevice device, VkSwapchainKHR swapchain, const VkSetLatencyMarkerInfoNV *info)
{
	const VkDispatch *dispatch = find_dispatch(device);

	if (dispatch && dispatch->next_set_latency_marker)
		dispatch->next_set_latency_marker(device, swapchain, info);
	if (vk_mods_active && info && info->marker == VK_LATENCY_MARKER_PRESENT_START_NV)
		VkModsLatencyMarker(device, info->presentID);
}

// Instance lookups may precede device creation. Preserve the loader's original
// route for devices for which no interception table was installed.
template<auto Hook, auto Member, size_t Slot = 0, class Ret, class Handle, class... Args>
static PFN_vkVoidFunction instance_alias(PFN_vkVoidFunction real, Ret (VKAPI_PTR *)(Handle, Args...))
{
	static void *volatile original;
	void *prev = InterlockedCompareExchangePointer(&original, (void*)real, nullptr);
	if (prev && prev != (void*)real) {
		if constexpr (Slot + 1 < ARRAYSIZE(dispatch_tables))
			return instance_alias<Hook, Member, Slot + 1>(real, Hook);
		return real;
	}
	static constexpr auto route = +[](Handle handle, Args... args) -> Ret {
		const auto *table = find_dispatch(handle);
		if (table && table->next.*Member)
			return Hook(handle, args...);
		return reinterpret_cast<decltype(Hook)>(original)(handle, args...);
	};
	return reinterpret_cast<PFN_vkVoidFunction>(route);
}

static PFN_vkVoidFunction VKAPI_CALL Hooked_vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
	auto real = fnOrigGetInstanceProcAddr(instance, name);
	if (!real || !instance || !name) return real;
#define KHR_ALIAS(func) \
	if (!strcmp(name, "vk" #func "KHR")) \
		return instance_alias<Hooked_vk##func, &VkFuncs::func>(real, Hooked_vk##func);
	KHR_ALIAS(CmdCopyBufferToImage2)
	KHR_ALIAS(CmdCopyImage2)
	KHR_ALIAS(CmdBlitImage2)
	KHR_ALIAS(CmdResolveImage2)
	KHR_ALIAS(CmdPipelineBarrier2)
	KHR_ALIAS(CmdWaitEvents2)
	KHR_ALIAS(QueueSubmit2)
#undef KHR_ALIAS
	return real;
}

static PFN_vkVoidFunction VKAPI_CALL Hooked_vkGetDeviceProcAddr(VkDevice device, const char *name)
{
	PFN_vkVoidFunction real = fnOrigGetDeviceProcAddr(device, name);
	const VkDispatch *dispatch;

	if (!real || !name || !device)
		return real;

	dispatch = find_dispatch(device);
	if (!dispatch)
		return real;

#define X(func) \
	if (!strcmp(name, "vk" #func)) \
		return dispatch->next.func ? (PFN_vkVoidFunction)Hooked_vk##func : real;
	VK_DEVICE_FUNCS(X)
#undef X

	// The name it had as an extension, for the same function
	if (!strcmp(name, "vkBindBufferMemory2KHR") && dispatch->next.BindBufferMemory2)
		return (PFN_vkVoidFunction)Hooked_vkBindBufferMemory2;
	if (!strcmp(name, "vkCmdCopyBuffer2KHR") && dispatch->next.CmdCopyBuffer2)
		return (PFN_vkVoidFunction)Hooked_vkCmdCopyBuffer2;
	if (!strcmp(name, "vkCmdBlitImage2KHR") && dispatch->next.CmdBlitImage2 && real)
		return (PFN_vkVoidFunction)Hooked_vkCmdBlitImage2;
	if (!strcmp(name, "vkCmdResolveImage2KHR") && dispatch->next.CmdResolveImage2 && real)
		return (PFN_vkVoidFunction)Hooked_vkCmdResolveImage2;
	if (!strcmp(name, "vkCmdCopyImage2KHR") && dispatch->next.CmdCopyImage2)
		return (PFN_vkVoidFunction)Hooked_vkCmdCopyImage2;
	if (!strcmp(name, "vkCmdBindVertexBuffers2EXT") && dispatch->next.CmdBindVertexBuffers2)
		return (PFN_vkVoidFunction)Hooked_vkCmdBindVertexBuffers2;
	if (!strcmp(name, "vkCreateDescriptorUpdateTemplateKHR") && dispatch->next.CreateDescriptorUpdateTemplate)
		return (PFN_vkVoidFunction)Hooked_vkCreateDescriptorUpdateTemplate;
	if (!strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR") && dispatch->next.UpdateDescriptorSetWithTemplate)
		return (PFN_vkVoidFunction)Hooked_vkUpdateDescriptorSetWithTemplate;
	if (!strcmp(name, "vkQueueSubmit2KHR") && dispatch->next.QueueSubmit2)
		return (PFN_vkVoidFunction)Hooked_vkQueueSubmit2;
	if ((!strcmp(name, "vkCmdDrawIndirectCountKHR") || !strcmp(name, "vkCmdDrawIndirectCountAMD")) && dispatch->next.CmdDrawIndirectCount)
		return (PFN_vkVoidFunction)Hooked_vkCmdDrawIndirectCount;
	if ((!strcmp(name, "vkCmdDrawIndexedIndirectCountKHR") || !strcmp(name, "vkCmdDrawIndexedIndirectCountAMD"))
	    && dispatch->next.CmdDrawIndexedIndirectCount)
		return (PFN_vkVoidFunction)Hooked_vkCmdDrawIndexedIndirectCount;
	if (!strcmp(name, "vkSetLatencyMarkerNV") && dispatch->next_set_latency_marker)
		return (PFN_vkVoidFunction)Hooked_vkSetLatencyMarkerNV;
	// And the name it has in Vulkan 1.4
	if (!strcmp(name, "vkMapMemory2") && dispatch->next.MapMemory2KHR && real)
		return (PFN_vkVoidFunction)Hooked_vkMapMemory2KHR;
	if (!strcmp(name, "vkUnmapMemory2") && dispatch->next.UnmapMemory2KHR && real)
		return (PFN_vkVoidFunction)Hooked_vkUnmapMemory2KHR;
	if (!strcmp(name, "vkCmdPipelineBarrier2KHR") && dispatch->next.CmdPipelineBarrier2 && real)
		return (PFN_vkVoidFunction)Hooked_vkCmdPipelineBarrier2;
	if (!strcmp(name, "vkCmdWaitEvents2KHR") && dispatch->next.CmdWaitEvents2 && real)
		return (PFN_vkVoidFunction)Hooked_vkCmdWaitEvents2;
	if (!strcmp(name, "vkCmdCopyBufferToImage2KHR") && dispatch->next.CmdCopyBufferToImage2 && real)
		return (PFN_vkVoidFunction)Hooked_vkCmdCopyBufferToImage2;
	if (!strcmp(name, "vkCmdBindIndexBuffer2") && dispatch->next.CmdBindIndexBuffer2KHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdBindIndexBuffer2KHR;
	if (!strcmp(name, "vkCmdBindDescriptorSets2") && dispatch->next.CmdBindDescriptorSets2KHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdBindDescriptorSets2KHR;
	if (!strcmp(name, "vkCmdPushDescriptorSet") && dispatch->next.CmdPushDescriptorSetKHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdPushDescriptorSetKHR;
	if (!strcmp(name, "vkCmdPushDescriptorSetWithTemplate") && dispatch->next.CmdPushDescriptorSetWithTemplateKHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdPushDescriptorSetWithTemplateKHR;
	if (!strcmp(name, "vkCmdPushDescriptorSet2") && dispatch->next.CmdPushDescriptorSet2KHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdPushDescriptorSet2KHR;
	if (!strcmp(name, "vkCmdPushDescriptorSetWithTemplate2") && dispatch->next.CmdPushDescriptorSetWithTemplate2KHR)
		return (PFN_vkVoidFunction)Hooked_vkCmdPushDescriptorSetWithTemplate2KHR;

	return real;
}

static ExportHook loader_export_hooks[] = {
	{ "vkCreateInstance", (void**)&fnOrigCreateInstance, (void*)Hooked_vkCreateInstance },
	{ "vkCreateDevice", (void**)&fnOrigCreateDevice, (void*)Hooked_vkCreateDevice },
	{ "vkGetInstanceProcAddr", (void**)&fnOrigGetInstanceProcAddr, (void*)Hooked_vkGetInstanceProcAddr },
	{ "vkGetDeviceProcAddr", (void**)&fnOrigGetDeviceProcAddr, (void*)Hooked_vkGetDeviceProcAddr },
};

// With export_hooks_lock held
static void hook_exports(HMODULE vulkan)
{
	LONG unloads = vulkan_unloads;
	void *unloaded_from = NULL;

	watch_unloads();
	if (unloads != vulkan_unloads_seen) {
		vulkan_unloads_seen = unloads;
		unloaded_from = hooked_vulkan;
		forget_export_hooks(loader_export_hooks, ARRAYSIZE(loader_export_hooks));
		forget_export_hooks(device_export_hooks, ARRAYSIZE(device_export_hooks));
	}
	hooked_vulkan = vulkan;
	refresh_export_hooks(vulkan, loader_export_hooks, ARRAYSIZE(loader_export_hooks), "instances and devices", unloaded_from);
	if (device_exports_wanted)
		refresh_export_hooks(vulkan, device_export_hooks, ARRAYSIZE(device_export_hooks), "devices", unloaded_from);
}

// Called after every LoadLibraryExW, which is also where vulkan-1.dll comes
// back if it was unloaded
void VkHookExports()
{
	HMODULE vulkan;

	// Kept loaded while its code is looked at
	if (!GetModuleHandleExW(0, L"vulkan-1.dll", &vulkan))
		return;
	AcquireSRWLockExclusive(&export_hooks_lock);
	hook_exports(vulkan);
	ReleaseSRWLockExclusive(&export_hooks_lock);
	FreeLibrary(vulkan);
}
