/*
Copyright (C) 2018 ezQuake team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/

// vk_renderpass.c
// - Vulkan render pass creation

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"
#include "r_state.h"

#include "vk_local.h"

static VkRenderPass renderPasses[vk_renderpass_count];

qbool VK_RenderPassCreate(vk_renderpass_id id)
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference colorAttachmentRef;
	VkAttachmentReference depthAttachmentRef;
	VkSubpassDescription subpass;
	VkRenderPassCreateInfo renderPassInfo;

	VK_InitialiseStructure(attachments);
	VK_InitialiseStructure(colorAttachmentRef);
	VK_InitialiseStructure(depthAttachmentRef);

	// single color buffer attachment
	attachments[0].format = vk_options.physicalDeviceSurfaceFormat.format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	colorAttachmentRef.attachment = 0;
	colorAttachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	// depth buffer attachment (contents are discarded every frame)
	attachments[1].format = vk_options.depthFormat;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	depthAttachmentRef.attachment = 1;
	depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	// Sub-passes
	VK_InitialiseStructure(subpass);
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorAttachmentRef;
	subpass.pDepthStencilAttachment = &depthAttachmentRef;

	// Render pass
	VK_InitialiseStructure(renderPassInfo);
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = 2;
	renderPassInfo.pAttachments = attachments;
	renderPassInfo.subpassCount = 1;
	renderPassInfo.pSubpasses = &subpass;

	if (vkCreateRenderPass(vk_options.logicalDevice, &renderPassInfo, NULL, &renderPasses[id]) != VK_SUCCESS) {
		return false;
	}

	return true;
}

static qbool VK_DepthFormatHasStencil(VkFormat format)
{
	return format == VK_FORMAT_D16_UNORM_S8_UINT ||
		format == VK_FORMAT_D24_UNORM_S8_UINT ||
		format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

static VkFormat VK_SelectDepthFormat(void)
{
	static const VkFormat candidates[] = {
		VK_FORMAT_D32_SFLOAT,
		VK_FORMAT_D24_UNORM_S8_UINT,
		VK_FORMAT_D16_UNORM,
	};
	size_t i;

	for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
		VkFormatProperties properties;

		vkGetPhysicalDeviceFormatProperties(vk_options.physicalDevice, candidates[i], &properties);
		if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
			return candidates[i];
		}
	}

	return VK_FORMAT_UNDEFINED;
}

void VK_DestroyDepthResources(void)
{
	if (vk_options.depthImageView != VK_NULL_HANDLE) {
		vkDestroyImageView(vk_options.logicalDevice, vk_options.depthImageView, NULL);
		vk_options.depthImageView = VK_NULL_HANDLE;
	}
	if (vk_options.depthImage != VK_NULL_HANDLE) {
		vkDestroyImage(vk_options.logicalDevice, vk_options.depthImage, NULL);
		vk_options.depthImage = VK_NULL_HANDLE;
	}
	if (vk_options.depthMemory != VK_NULL_HANDLE) {
		vkFreeMemory(vk_options.logicalDevice, vk_options.depthMemory, NULL);
		vk_options.depthMemory = VK_NULL_HANDLE;
	}
}

qbool VK_CreateDepthResources(void)
{
	VkImageCreateInfo imageInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkImageViewCreateInfo viewInfo = { 0 };
	uint32_t i;

	if (vk_options.swapChain.imageSize.width == 0 || vk_options.swapChain.imageSize.height == 0) {
		return false;
	}

	VK_DestroyDepthResources();

	vk_options.depthFormat = VK_SelectDepthFormat();
	if (vk_options.depthFormat == VK_FORMAT_UNDEFINED) {
		Con_Printf("vulkan: no depth-stencil format available\n");
		return false;
	}

	imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.extent.width = vk_options.swapChain.imageSize.width;
	imageInfo.extent.height = vk_options.swapChain.imageSize.height;
	imageInfo.extent.depth = 1;
	imageInfo.mipLevels = 1;
	imageInfo.arrayLayers = 1;
	imageInfo.format = vk_options.depthFormat;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateImage(vk_options.logicalDevice, &imageInfo, NULL, &vk_options.depthImage) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create depth image\n");
		return false;
	}

	vkGetImageMemoryRequirements(vk_options.logicalDevice, vk_options.depthImage, &memRequirements);
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memRequirements.memoryTypeBits & (1u << i)) &&
			(memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
			break;
		}
	}
	if (i == memoryProperties.memoryTypeCount) {
		i = 0;
	}

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	memAllocInfo.allocationSize = memRequirements.size;
	memAllocInfo.memoryTypeIndex = i;
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &vk_options.depthMemory) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to allocate depth image memory\n");
		VK_DestroyDepthResources();
		return false;
	}
	if (vkBindImageMemory(vk_options.logicalDevice, vk_options.depthImage, vk_options.depthMemory, 0) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to bind depth image memory\n");
		VK_DestroyDepthResources();
		return false;
	}

	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.image = vk_options.depthImage;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = vk_options.depthFormat;
	viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	if (VK_DepthFormatHasStencil(vk_options.depthFormat)) {
		viewInfo.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
	}
	viewInfo.subresourceRange.baseMipLevel = 0;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.baseArrayLayer = 0;
	viewInfo.subresourceRange.layerCount = 1;
	if (vkCreateImageView(vk_options.logicalDevice, &viewInfo, NULL, &vk_options.depthImageView) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create depth image view\n");
		VK_DestroyDepthResources();
		return false;
	}

	return true;
}

void VK_RenderPassDelete(void)
{
	int i;

	for (i = 0; i < vk_renderpass_count; ++i) {
		if (renderPasses[i]) {
			vkDestroyRenderPass(vk_options.logicalDevice, renderPasses[i], NULL);
			renderPasses[i] = VK_NULL_HANDLE;
		}
	}
}

VkRenderPass VK_RenderPassGet(vk_renderpass_id id)
{
	if (id < 0 || id >= vk_renderpass_count) {
		return VK_NULL_HANDLE;
	}

	return renderPasses[id];
}

#endif // RENDERER_OPTION_VULKAN
