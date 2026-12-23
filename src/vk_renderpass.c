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

/* Shared dependencies for the main scene render passes.  Render pass
 * compatibility requires identical dependency lists, so the outline-off and
 * post-process variants keep the same synchronization as
 * vk_renderpass_none.  The external dependency publishes colour/depth writes
 * to any following fragment shader (world-outline overlay or post-process). */
static void VK_RenderPassMainDependencies(VkSubpassDependency dependencies[2])
{
	VK_InitialiseStructure(dependencies[0]);
	VK_InitialiseStructure(dependencies[1]);

	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependencies[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
	dependencies[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

	// Make the rendered colour available for the transfer/present path, or
	// for the post-process shader that samples the offscreen target.
	dependencies[1].srcSubpass = 0;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	dependencies[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
}

static qbool VK_RenderPassCreateMain(vk_renderpass_id id, qbool offscreen)
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference colorAttachmentRef;
	VkAttachmentReference depthAttachmentRef;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo renderPassInfo;

	VK_InitialiseStructure(attachments);
	VK_InitialiseStructure(colorAttachmentRef);
	VK_InitialiseStructure(depthAttachmentRef);
	VK_RenderPassMainDependencies(dependencies);

	// Colour: filled by the world pass, presented after this pass.
	attachments[0].format = vk_options.physicalDeviceSurfaceFormat.format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	attachments[0].finalLayout = offscreen ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	colorAttachmentRef.attachment = 0;
	colorAttachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	// Depth: continues from the world pass so entities are occluded by it.
	attachments[1].format = vk_options.depthFormat;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	depthAttachmentRef.attachment = 1;
	depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	VK_InitialiseStructure(subpass);
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorAttachmentRef;
	subpass.pDepthStencilAttachment = &depthAttachmentRef;

	VK_InitialiseStructure(renderPassInfo);
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = 2;
	renderPassInfo.pAttachments = attachments;
	renderPassInfo.subpassCount = 1;
	renderPassInfo.pSubpasses = &subpass;
	renderPassInfo.dependencyCount = 2;
	renderPassInfo.pDependencies = dependencies;

	return vkCreateRenderPass(vk_options.logicalDevice, &renderPassInfo, NULL, &renderPasses[id]) == VK_SUCCESS;
}

/* Single-pass world + entities pass used when world outlines are off.  It is
 * attachment-compatible with vk_renderpass_none, so the existing main
 * framebuffers and pipelines can be reused without touching the capture
 * attachment. */
static qbool VK_RenderPassCreateMainClear(vk_renderpass_id id, qbool offscreen)
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference colorAttachmentRef;
	VkAttachmentReference depthAttachmentRef;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo renderPassInfo;

	VK_InitialiseStructure(attachments);
	VK_InitialiseStructure(colorAttachmentRef);
	VK_InitialiseStructure(depthAttachmentRef);
	VK_RenderPassMainDependencies(dependencies);

	// Scene colour, cleared by this pass and presented afterwards.  The
	// offscreen variant starts from COLOR_ATTACHMENT_OPTIMAL because the
	// command buffer inserts a barrier before beginning the pass.
	attachments[0].format = vk_options.physicalDeviceSurfaceFormat.format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = offscreen ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = offscreen ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	colorAttachmentRef.attachment = 0;
	colorAttachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	// Depth, cleared and consumed within this same pass.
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

	VK_InitialiseStructure(subpass);
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorAttachmentRef;
	subpass.pDepthStencilAttachment = &depthAttachmentRef;

	VK_InitialiseStructure(renderPassInfo);
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = 2;
	renderPassInfo.pAttachments = attachments;
	renderPassInfo.subpassCount = 1;
	renderPassInfo.pSubpasses = &subpass;
	renderPassInfo.dependencyCount = 2;
	renderPassInfo.pDependencies = dependencies;

	return vkCreateRenderPass(vk_options.logicalDevice, &renderPassInfo, NULL, &renderPasses[id]) == VK_SUCCESS;
}

static qbool VK_RenderPassCreateWorldNormals(vk_renderpass_id id, qbool offscreen)
{
	VkAttachmentDescription attachments[3];
	VkAttachmentReference colorAttachmentRefs[2];
	VkAttachmentReference depthAttachmentRef;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo renderPassInfo;

	if (vk_options.worldNormalsFormat == VK_FORMAT_UNDEFINED) {
		return false;
	}

	VK_InitialiseStructure(attachments);
	VK_InitialiseStructure(colorAttachmentRefs);
	VK_InitialiseStructure(depthAttachmentRef);
	VK_InitialiseStructure(dependencies);

	// Scene colour.
	attachments[0].format = vk_options.physicalDeviceSurfaceFormat.format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = offscreen ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	colorAttachmentRefs[0].attachment = 0;
	colorAttachmentRefs[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	// Depth, kept for the entity pass.
	attachments[1].format = vk_options.depthFormat;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	depthAttachmentRef.attachment = 1;
	depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	// World normal + linear depth capture (gl_outline & 2).
	attachments[2].format = vk_options.worldNormalsFormat;
	attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[2].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	colorAttachmentRefs[1].attachment = 2;
	colorAttachmentRefs[1].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VK_InitialiseStructure(subpass);
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 2;
	subpass.pColorAttachments = colorAttachmentRefs;
	subpass.pDepthStencilAttachment = &depthAttachmentRef;

	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependencies[0].srcAccessMask = 0;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependencies[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

	// Publish colour/depth to the main pass and the normals texture to the
	// outline shader.
	dependencies[1].srcSubpass = 0;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
	dependencies[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

	VK_InitialiseStructure(renderPassInfo);
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = 3;
	renderPassInfo.pAttachments = attachments;
	renderPassInfo.subpassCount = 1;
	renderPassInfo.pSubpasses = &subpass;
	renderPassInfo.dependencyCount = 2;
	renderPassInfo.pDependencies = dependencies;

	return vkCreateRenderPass(vk_options.logicalDevice, &renderPassInfo, NULL, &renderPasses[id]) == VK_SUCCESS;
}

/* Post-process output pass: a fullscreen triangle reads the offscreen scene
 * colour and writes the final image to the swapchain. */
static qbool VK_RenderPassCreatePresent(void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference colorAttachmentRef;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo renderPassInfo;

	VK_InitialiseStructure(attachment);
	VK_InitialiseStructure(colorAttachmentRef);
	VK_InitialiseStructure(subpass);
	VK_InitialiseStructure(dependency);

	attachment.format = vk_options.physicalDeviceSurfaceFormat.format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	colorAttachmentRef.attachment = 0;
	colorAttachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorAttachmentRef;

	// The scene passes have already published the offscreen colour; this
	// makes that write visible to the post-process fragment shader.
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

	VK_InitialiseStructure(renderPassInfo);
	renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	renderPassInfo.attachmentCount = 1;
	renderPassInfo.pAttachments = &attachment;
	renderPassInfo.subpassCount = 1;
	renderPassInfo.pSubpasses = &subpass;
	renderPassInfo.dependencyCount = 1;
	renderPassInfo.pDependencies = &dependency;

	return vkCreateRenderPass(vk_options.logicalDevice, &renderPassInfo, NULL, &renderPasses[vk_renderpass_present]) == VK_SUCCESS;
}

qbool VK_RenderPassCreate(vk_renderpass_id id)
{
	switch (id) {
	case vk_renderpass_none:
		return VK_RenderPassCreateMain(id, false);
	case vk_renderpass_offscreen_none:
		return VK_RenderPassCreateMain(id, true);
	case vk_renderpass_main_clear:
		return VK_RenderPassCreateMainClear(id, false);
	case vk_renderpass_offscreen_main_clear:
		return VK_RenderPassCreateMainClear(id, true);
	case vk_renderpass_world_normals:
		return VK_RenderPassCreateWorldNormals(id, false);
	case vk_renderpass_offscreen_world_normals:
		return VK_RenderPassCreateWorldNormals(id, true);
	case vk_renderpass_present:
		return VK_RenderPassCreatePresent();
	default:
		return false;
	}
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

static VkFormat VK_SelectWorldNormalsFormat(void)
{
	/* One RGBA8 texel: two octahedral normal bytes plus a 16-bit
	 * depth/surface-type value.  The screen-space outline reads this
	 * texture five times per output pixel, so this halves the captured
	 * bytes compared with the old RGBA16F format while staying on the
	 * regular float texture fetch path. */
	static const VkFormat candidates[] = {
		VK_FORMAT_R8G8B8A8_UNORM,
	};
	size_t i;

	for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
		VkFormatProperties properties;
		VkFormatFeatureFlags required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

		vkGetPhysicalDeviceFormatProperties(vk_options.physicalDevice, candidates[i], &properties);
		if ((properties.optimalTilingFeatures & required) == required) {
			return candidates[i];
		}
	}

	return VK_FORMAT_UNDEFINED;
}

void VK_DestroyWorldNormalsResources(void)
{
	if (vk_options.worldNormalsImageView != VK_NULL_HANDLE) {
		vkDestroyImageView(vk_options.logicalDevice, vk_options.worldNormalsImageView, NULL);
		vk_options.worldNormalsImageView = VK_NULL_HANDLE;
	}
	if (vk_options.worldNormalsImage != VK_NULL_HANDLE) {
		vkDestroyImage(vk_options.logicalDevice, vk_options.worldNormalsImage, NULL);
		vk_options.worldNormalsImage = VK_NULL_HANDLE;
	}
	if (vk_options.worldNormalsMemory != VK_NULL_HANDLE) {
		vkFreeMemory(vk_options.logicalDevice, vk_options.worldNormalsMemory, NULL);
		vk_options.worldNormalsMemory = VK_NULL_HANDLE;
	}
}

qbool VK_CreateWorldNormalsResources(void)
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

	VK_DestroyWorldNormalsResources();

	vk_options.worldNormalsFormat = VK_SelectWorldNormalsFormat();
	if (vk_options.worldNormalsFormat == VK_FORMAT_UNDEFINED) {
		Con_Printf("vulkan: no world-normals format available\n");
		return false;
	}

	imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.extent.width = vk_options.swapChain.imageSize.width;
	imageInfo.extent.height = vk_options.swapChain.imageSize.height;
	imageInfo.extent.depth = 1;
	imageInfo.mipLevels = 1;
	imageInfo.arrayLayers = 1;
	imageInfo.format = vk_options.worldNormalsFormat;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateImage(vk_options.logicalDevice, &imageInfo, NULL, &vk_options.worldNormalsImage) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create world-normals image\n");
		return false;
	}

	vkGetImageMemoryRequirements(vk_options.logicalDevice, vk_options.worldNormalsImage, &memRequirements);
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
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &vk_options.worldNormalsMemory) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to allocate world-normals image memory\n");
		VK_DestroyWorldNormalsResources();
		return false;
	}
	if (vkBindImageMemory(vk_options.logicalDevice, vk_options.worldNormalsImage, vk_options.worldNormalsMemory, 0) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to bind world-normals image memory\n");
		VK_DestroyWorldNormalsResources();
		return false;
	}

	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.image = vk_options.worldNormalsImage;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = vk_options.worldNormalsFormat;
	viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	viewInfo.subresourceRange.baseMipLevel = 0;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.baseArrayLayer = 0;
	viewInfo.subresourceRange.layerCount = 1;
	if (vkCreateImageView(vk_options.logicalDevice, &viewInfo, NULL, &vk_options.worldNormalsImageView) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create world-normals image view\n");
		VK_DestroyWorldNormalsResources();
		return false;
	}

	return true;
}

void VK_DestroyPostProcessResources(void)
{
	if (vk_options.postProcessPresentFramebuffers) {
		uint32_t i;

		for (i = 0; i < (uint32_t)vk_options.swapChain.imageCount; ++i) {
			if (vk_options.postProcessPresentFramebuffers[i] != VK_NULL_HANDLE) {
				vkDestroyFramebuffer(vk_options.logicalDevice, vk_options.postProcessPresentFramebuffers[i], NULL);
			}
		}
		Q_free(vk_options.postProcessPresentFramebuffers);
		vk_options.postProcessPresentFramebuffers = NULL;
	}
	if (vk_options.postProcessTargets) {
		uint32_t i;

		for (i = 0; i < vk_options.postProcessTargetCount; ++i) {
			vk_post_process_target_t* target = &vk_options.postProcessTargets[i];

			if (target->sceneFramebuffer != VK_NULL_HANDLE) {
				vkDestroyFramebuffer(vk_options.logicalDevice, target->sceneFramebuffer, NULL);
				target->sceneFramebuffer = VK_NULL_HANDLE;
			}
			if (target->clearFramebuffer != VK_NULL_HANDLE) {
				vkDestroyFramebuffer(vk_options.logicalDevice, target->clearFramebuffer, NULL);
				target->clearFramebuffer = VK_NULL_HANDLE;
			}
			if (target->worldFramebuffer != VK_NULL_HANDLE) {
				vkDestroyFramebuffer(vk_options.logicalDevice, target->worldFramebuffer, NULL);
				target->worldFramebuffer = VK_NULL_HANDLE;
			}
			if (target->imageView != VK_NULL_HANDLE) {
				vkDestroyImageView(vk_options.logicalDevice, target->imageView, NULL);
				target->imageView = VK_NULL_HANDLE;
			}
			if (target->image != VK_NULL_HANDLE) {
				vkDestroyImage(vk_options.logicalDevice, target->image, NULL);
				target->image = VK_NULL_HANDLE;
			}
			if (target->memory != VK_NULL_HANDLE) {
				vkFreeMemory(vk_options.logicalDevice, target->memory, NULL);
				target->memory = VK_NULL_HANDLE;
			}
		}
		Q_free(vk_options.postProcessTargets);
		vk_options.postProcessTargets = NULL;
	}
	vk_options.postProcessTargetCount = 0;
	vk_options.postProcessFormat = VK_FORMAT_UNDEFINED;
	vk_options.postProcessAvailable = false;
}

qbool VK_CreatePostProcessResources(void)
{
	VkFormat format = vk_options.physicalDeviceSurfaceFormat.format;
	VkFormatProperties formatProperties;
	VkImageCreateInfo imageInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkImageViewCreateInfo viewInfo = { 0 };
	uint32_t i;

	if (vk_options.swapChain.imageSize.width == 0 || vk_options.swapChain.imageSize.height == 0 ||
		vk_options.swapChain.imageCount <= 0) {
		return false;
	}

	VK_DestroyPostProcessResources();

	vkGetPhysicalDeviceFormatProperties(vk_options.physicalDevice, format, &formatProperties);
	if (!(formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) ||
		!(formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
		Con_Printf("vulkan: gamma/contrast post-processing unavailable (surface format cannot be sampled)\n");
		return true;
	}

	vk_options.postProcessFormat = format;
	vk_options.postProcessTargets = Q_malloc(vk_options.swapChain.imageCount * sizeof(vk_options.postProcessTargets[0]));
	memset(vk_options.postProcessTargets, 0, vk_options.swapChain.imageCount * sizeof(vk_options.postProcessTargets[0]));
	vk_options.postProcessTargetCount = vk_options.swapChain.imageCount;

	imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.extent.width = vk_options.swapChain.imageSize.width;
	imageInfo.extent.height = vk_options.swapChain.imageSize.height;
	imageInfo.extent.depth = 1;
	imageInfo.mipLevels = 1;
	imageInfo.arrayLayers = 1;
	imageInfo.format = format;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);

	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = format;
	viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	viewInfo.subresourceRange.baseMipLevel = 0;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.baseArrayLayer = 0;
	viewInfo.subresourceRange.layerCount = 1;

	for (i = 0; i < vk_options.postProcessTargetCount; ++i) {
		vk_post_process_target_t* target = &vk_options.postProcessTargets[i];

		if (vkCreateImage(vk_options.logicalDevice, &imageInfo, NULL, &target->image) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to create post-processing image\n");
			VK_DestroyPostProcessResources();
			return true;
		}

		vkGetImageMemoryRequirements(vk_options.logicalDevice, target->image, &memRequirements);
		{
			uint32_t memoryType;
			for (memoryType = 0; memoryType < memoryProperties.memoryTypeCount; ++memoryType) {
				if ((memRequirements.memoryTypeBits & (1u << memoryType)) &&
					(memoryProperties.memoryTypes[memoryType].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
					break;
				}
			}
			if (memoryType == memoryProperties.memoryTypeCount) {
				memoryType = 0;
			}

			memAllocInfo.allocationSize = memRequirements.size;
			memAllocInfo.memoryTypeIndex = memoryType;
		}
		if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &target->memory) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to allocate post-processing image memory\n");
			VK_DestroyPostProcessResources();
			return true;
		}
		if (vkBindImageMemory(vk_options.logicalDevice, target->image, target->memory, 0) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to bind post-processing image memory\n");
			VK_DestroyPostProcessResources();
			return true;
		}

		viewInfo.image = target->image;
		if (vkCreateImageView(vk_options.logicalDevice, &viewInfo, NULL, &target->imageView) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to create post-processing image view\n");
			VK_DestroyPostProcessResources();
			return true;
		}
	}

	vk_options.postProcessAvailable = true;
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
