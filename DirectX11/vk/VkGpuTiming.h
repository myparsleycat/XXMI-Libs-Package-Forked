#pragma once

#include "VkCommon.h"

// For the spike log: how long the GPU spends on each frame on each queue, and
// what the queue was idle for between batches. Each batch gets a command
// buffer of ours before and after it that writes a timestamp, and the results
// are read without waiting a few frames later. A queue of a family without
// timestamps is not measured. Without calibrated timestamps the time a queue
// waited for the CPU is not told apart.

struct VkGpuTimingApi {
	PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties;
	PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;
	PFN_vkCreateQueryPool CreateQueryPool;
	PFN_vkDestroyQueryPool DestroyQueryPool;
	PFN_vkGetQueryPoolResults GetQueryPoolResults;
	PFN_vkCreateCommandPool CreateCommandPool;
	PFN_vkDestroyCommandPool DestroyCommandPool;
	PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
	PFN_vkBeginCommandBuffer BeginCommandBuffer;
	PFN_vkEndCommandBuffer EndCommandBuffer;
	PFN_vkCmdResetQueryPool CmdResetQueryPool;
	PFN_vkCmdWriteTimestamp CmdWriteTimestamp;
	// The KHR or EXT one, NULL if the device has neither turned on
	PFN_vkGetCalibratedTimestampsKHR GetCalibratedTimestamps;
};

void VkGpuTimingDevice(VkDevice device, VkPhysicalDevice physical_device, const VkGpuTimingApi *api);
// Before the device is destroyed, when the game has to have waited for it
void VkGpuTimingForgetDevice(VkDevice device);
void VkGpuTimingQueue(VkDevice device, VkQueue queue, uint32_t family);

// What to pass on in place of the batches submitted: a copy with our command
// buffers around them, or the batches given. The copy lives until the next
// call on the same thread. mod_semaphore: the last wait semaphore of the first
// batch is one the mods added; mod_wait: and its value was not reached yet.
// ours: the batches are the mods' own work.
const VkSubmitInfo* VkGpuTimingSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits,
		bool mod_semaphore, bool mod_wait, bool ours);
const VkSubmitInfo2* VkGpuTimingSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits);

// The submissions since the previous Present make up the frame the spike log
// knows by frame_no
void VkGpuTimingPresent(VkQueue queue, unsigned frame_no);
