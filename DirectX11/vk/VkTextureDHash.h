#pragma once

struct TextureHashQuery;

#include "VkDrawPath.h"
#include "../DHashRect.h"
#include <memory>
#include <dxgiformat.h>

struct ID3D11ShaderResourceView;
struct VkDHashView;
class CaptureReadback;
class FingerprintReadback;
std::shared_ptr<CaptureReadback> VkCaptureStorage(VkCommandBuffer cmd, VkDeviceSize size,
	VkBuffer &buffer, VkDeviceSize &offset, bool lod = false);
void VkDHashDevice(VkDevice device, VkPhysicalDevice physical, const VkModsApi &api,
	PFN_vkGetPhysicalDeviceQueueFamilyProperties families, PFN_vkGetPhysicalDeviceFormatProperties formats,
	PFN_vkCreateComputePipelines compute,
	PFN_vkCmdDispatch dispatch, PFN_vkCmdPushConstants push);
void VkDHashForgetDevice(VkDevice device);
void VkDHashIdle(VkDevice device, VkQueue queue);
void VkDHashQueue(VkDevice device, VkQueue queue, uint32_t family);
void VkDHashImage(VkDevice device, VkImage image, const VkImageCreateInfo &info);
void VkDHashForgetImage(VkImage image);
void VkDHashViewCreated(VkImageView view, const VkImageViewCreateInfo &info, DXGI_FORMAT format);
void VkDHashForgetView(VkImageView view);
void VkDHashPublishViews(uint32_t slots, const VkImageView *native, ID3D11ShaderResourceView **srvs);
bool VkDHashBindingMatches(VkDescriptorSet set, UINT binding, VkImageView view, VkImageLayout *layout);
bool VkDHashQuery(const std::shared_ptr<VkDHashView> &view, VkCommandBuffer cmd, VkDescriptorSet set,
	UINT binding, UINT preferred, bool rehash, TextureHashQuery &query);
std::shared_ptr<FingerprintReadback> VkCaptureFingerprint(VkCommandBuffer cmd, VkDescriptorSet set, UINT binding,
	VkImageView view, UINT preferred, DXGI_FORMAT &format);
void VkDHashAllocated(VkCommandPool pool, uint32_t count, const VkCommandBuffer *cmds);
void VkDHashFree(VkCommandPool pool, uint32_t count, const VkCommandBuffer *cmds);
void VkDHashResetPool(VkCommandPool pool, bool destroy);
void VkDHashBegin(VkCommandBuffer cmd);
void VkDHashExecute(VkCommandBuffer cmd, uint32_t count, const VkCommandBuffer *secondary);
void VkDHashChange(VkCommandBuffer cmd, VkImage image, unsigned mip, DHashRect dst = {0, 0, ~0u, ~0u},
	VkImage source = VK_NULL_HANDLE, unsigned source_mip = 0, DHashRect src = {});
void VkDHashBarrier(VkCommandBuffer cmd, VkImage image, VkImageSubresourceRange range, bool discard);
const VkSubmitInfo *VkDHashSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits);
const VkSubmitInfo2 *VkDHashSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits);
void VkDHashSubmitted(VkQueue queue, VkResult result);
