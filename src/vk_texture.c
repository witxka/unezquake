/*
Copyright (C) 2018 ezQuake team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (any later version).

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/

// vk_texture.c
// - Vulkan texture creation/deletion and pixel uploads
//   NOTE: cubemap uploads and mipmap generation are still work in progress.

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"

#include "vk_local.h"
#include "r_texture.h"
#include "r_texture_internal.h"
#include "r_renderer.h"
#include "r_local.h"

typedef struct vk_texture_s {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkSampler sampler;
	VkDescriptorSet descriptorSet;
	VkImageLayout layout;
	texture_ref reference;
	int width;
	int height;
	texture_minification_id minification;
	texture_magnification_id magnification;
} vk_texture_t;

static vk_texture_t vk_textures[MAX_GLTEXTURES];

/* ------------------------------------------------------------------ */

static vk_texture_t* VK_TextureFindSlot(texture_ref texture)
{
	if (texture.index == 0 || texture.index >= MAX_GLTEXTURES) {
		return NULL;
	}

	return &vk_textures[texture.index];
}

VkImageView VK_TextureView(texture_ref texture)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);

	return slot ? slot->view : VK_NULL_HANDLE;
}

static void VK_TextureWriteDescriptor(vk_texture_t* slot)
{
	VkDescriptorImageInfo imageInfo = { 0 };
	VkWriteDescriptorSet writeDescriptorSet = { 0 };

	if (!slot->descriptorSet || !slot->view || !slot->sampler) {
		return;
	}

	imageInfo.sampler = slot->sampler;
	imageInfo.imageView = slot->view;
	imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	writeDescriptorSet.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writeDescriptorSet.dstSet = slot->descriptorSet;
	writeDescriptorSet.dstBinding = 0;
	writeDescriptorSet.descriptorCount = 1;
	writeDescriptorSet.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writeDescriptorSet.pImageInfo = &imageInfo;
	vkUpdateDescriptorSets(vk_options.logicalDevice, 1, &writeDescriptorSet, 0, NULL);
}

VkDescriptorSet VK_TextureDescriptorSet(texture_ref texture)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);
	VkDescriptorSetAllocateInfo allocInfo = { 0 };
	VkResult result;

	if (!slot || !slot->image || !slot->view) {
		return VK_NULL_HANDLE;
	}
	if (slot->descriptorSet) {
		return slot->descriptorSet;
	}
	if (!vk_options.worldTextureDescriptorPool || !vk_options.worldTextureSetLayout) {
		return VK_NULL_HANDLE;
	}

	allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocInfo.descriptorPool = vk_options.worldTextureDescriptorPool;
	allocInfo.descriptorSetCount = 1;
	allocInfo.pSetLayouts = &vk_options.worldTextureSetLayout;
	result = vkAllocateDescriptorSets(vk_options.logicalDevice, &allocInfo, &slot->descriptorSet);
	if (result != VK_SUCCESS) {
		slot->descriptorSet = VK_NULL_HANDLE;
		return VK_NULL_HANDLE;
	}

	VK_TextureWriteDescriptor(slot);
	return slot->descriptorSet;
}

static void VK_TextureDestroyResources(vk_texture_t* slot)
{
	VkDescriptorSet descriptorSet = slot->descriptorSet;

	if (descriptorSet && vk_options.worldTextureDescriptorPool) {
		vkFreeDescriptorSets(vk_options.logicalDevice, vk_options.worldTextureDescriptorPool, 1, &descriptorSet);
	}
	if (slot->sampler) {
		vkDestroySampler(vk_options.logicalDevice, slot->sampler, NULL);
	}
	if (slot->view) {
		vkDestroyImageView(vk_options.logicalDevice, slot->view, NULL);
	}
	if (slot->image) {
		vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
	}
	if (slot->memory) {
		vkFreeMemory(vk_options.logicalDevice, slot->memory, NULL);
	}

	memset(slot, 0, sizeof(*slot));
}

/* ------------------------------------------------------------------ */

static qbool VK_TextureEnsureImage(texture_ref texture, int width, int height, const char* name)
{
	vk_texture_t* slot;
	VkImageCreateInfo imageInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkImageViewCreateInfo viewInfo = { 0 };
	VkSamplerCreateInfo samplerInfo = { 0 };
	uint32_t i;

	if (texture.index == 0 || texture.index >= MAX_GLTEXTURES) {
		return false;
	}
	if (width <= 0) width = 8;
	if (height <= 0) height = 8;

	/* Textures may be allocated before the Vulkan device exists. */
	if (vk_options.logicalDevice == VK_NULL_HANDLE) {
		return false;
	}

	slot = &vk_textures[texture.index];
	if (slot->image && slot->width == width && slot->height == height) {
		return true;
	}

	/* Recreate the image if the size changed (or on first use).  Keep the
	 * descriptor set: it is rewritten once the new view exists. */
	if (slot->sampler) {
		vkDestroySampler(vk_options.logicalDevice, slot->sampler, NULL);
		slot->sampler = VK_NULL_HANDLE;
	}
	if (slot->view) {
		vkDestroyImageView(vk_options.logicalDevice, slot->view, NULL);
		slot->view = VK_NULL_HANDLE;
	}
	if (slot->image) {
		vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
		slot->image = VK_NULL_HANDLE;
	}
	if (slot->memory) {
		vkFreeMemory(vk_options.logicalDevice, slot->memory, NULL);
		slot->memory = VK_NULL_HANDLE;
	}

	imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.extent.width = width;
	imageInfo.extent.height = height;
	imageInfo.extent.depth = 1;
	imageInfo.mipLevels = 1;
	imageInfo.arrayLayers = 1;
	imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateImage(vk_options.logicalDevice, &imageInfo, NULL, &slot->image) != VK_SUCCESS) {
		Con_Printf("vulkan: vkCreateImage failed for %s\n", name ? name : "(unnamed)");
		return false;
	}

	vkGetImageMemoryRequirements(vk_options.logicalDevice, slot->image, &memRequirements);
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
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &slot->memory) != VK_SUCCESS) {
		Con_Printf("vulkan: vkAllocateMemory failed for %s\n", name ? name : "(unnamed)");
		vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
		slot->image = VK_NULL_HANDLE;
		return false;
	}
	vkBindImageMemory(vk_options.logicalDevice, slot->image, slot->memory, 0);

	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.image = slot->image;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
	viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	viewInfo.subresourceRange.baseMipLevel = 0;
	viewInfo.subresourceRange.levelCount = 1;
	viewInfo.subresourceRange.baseArrayLayer = 0;
	viewInfo.subresourceRange.layerCount = 1;
	if (vkCreateImageView(vk_options.logicalDevice, &viewInfo, NULL, &slot->view) != VK_SUCCESS) {
		Con_Printf("vulkan: vkCreateImageView failed for %s\n", name ? name : "(unnamed)");
		vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
		vkFreeMemory(vk_options.logicalDevice, slot->memory, NULL);
		slot->image = VK_NULL_HANDLE;
		slot->memory = VK_NULL_HANDLE;
		return false;
	}

	samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	samplerInfo.magFilter = VK_FILTER_NEAREST;
	samplerInfo.minFilter = VK_FILTER_NEAREST;
	samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	samplerInfo.borderColor = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
	samplerInfo.maxLod = 0.0f;
	if (vkCreateSampler(vk_options.logicalDevice, &samplerInfo, NULL, &slot->sampler) != VK_SUCCESS) {
		Con_Printf("vulkan: vkCreateSampler failed for %s\n", name ? name : "(unnamed)");
		vkDestroyImageView(vk_options.logicalDevice, slot->view, NULL);
		vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
		vkFreeMemory(vk_options.logicalDevice, slot->memory, NULL);
		slot->view = VK_NULL_HANDLE;
		slot->image = VK_NULL_HANDLE;
		slot->memory = VK_NULL_HANDLE;
		return false;
	}

	slot->width = width;
	slot->height = height;
	slot->reference = texture;
	slot->layout = VK_IMAGE_LAYOUT_UNDEFINED;

	/* R_TextureValid() (used by the HUD/draw code) relies on the game-side
	 * texture metadata's texnum being non-zero; the Vulkan renderer has no
	 * GLuint, so use the image handle as its marker. */
	gltextures[texture.index].texnum = (unsigned int)(uintptr_t)slot->image;

	VK_TextureWriteDescriptor(slot);
	return true;
}

/* ------------------------------------------------------------------ */

static qbool VK_SubmitImmediate(VkCommandBuffer cmd)
{
	VkSubmitInfo submitInfo = { 0 };

	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &cmd;
	if (vkQueueSubmit(vk_options.graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE) != VK_SUCCESS) {
		return false;
	}
	vkQueueWaitIdle(vk_options.graphicsQueue);

	return true;
}

static qbool VK_TextureUploadRegion(vk_texture_t* slot, int offsetx, int offsety, int width, int height, const byte* data)
{
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkBuffer stagingBuffer = VK_NULL_HANDLE;
	VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
	VkCommandBufferAllocateInfo cmdAllocInfo = { 0 };
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkCommandBufferBeginInfo beginInfo = { 0 };
	VkImageMemoryBarrier barrier = { 0 };
	VkBufferImageCopy region = { 0 };
	VkDeviceSize size = (VkDeviceSize)width * height * 4;
	void* mapped = NULL;
	uint32_t i;
	qbool result = false;

	if (!slot->image || !data || width <= 0 || height <= 0) {
		return false;
	}
	if (vk_options.commandPool == VK_NULL_HANDLE) {
		return false;
	}

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &stagingBuffer) != VK_SUCCESS) {
		return false;
	}

	vkGetBufferMemoryRequirements(vk_options.logicalDevice, stagingBuffer, &memRequirements);
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memRequirements.memoryTypeBits & (1u << i)) &&
			(memoryProperties.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
			(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
			break;
		}
	}
	if (i == memoryProperties.memoryTypeCount) {
		i = 0;
	}

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	memAllocInfo.allocationSize = memRequirements.size;
	memAllocInfo.memoryTypeIndex = i;
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &stagingMemory) != VK_SUCCESS) {
		vkDestroyBuffer(vk_options.logicalDevice, stagingBuffer, NULL);
		return false;
	}
	vkBindBufferMemory(vk_options.logicalDevice, stagingBuffer, stagingMemory, 0);

	if (vkMapMemory(vk_options.logicalDevice, stagingMemory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
		vkFreeMemory(vk_options.logicalDevice, stagingMemory, NULL);
		vkDestroyBuffer(vk_options.logicalDevice, stagingBuffer, NULL);
		return false;
	}
	memcpy(mapped, data, (size_t)size);
	vkUnmapMemory(vk_options.logicalDevice, stagingMemory);

	cmdAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmdAllocInfo.commandPool = vk_options.commandPool;
	cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmdAllocInfo.commandBufferCount = 1;
	if (vkAllocateCommandBuffers(vk_options.logicalDevice, &cmdAllocInfo, &cmd) != VK_SUCCESS) {
		vkFreeMemory(vk_options.logicalDevice, stagingMemory, NULL);
		vkDestroyBuffer(vk_options.logicalDevice, stagingBuffer, NULL);
		return false;
	}

	beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &beginInfo);

	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = slot->layout;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = slot->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	if (slot->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
		barrier.srcAccessMask = 0;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
			0, NULL, 0, NULL, 1, &barrier);
	}
	else {
		barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
			0, NULL, 0, NULL, 1, &barrier);
	}

	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1;
	region.imageOffset.x = offsetx;
	region.imageOffset.y = offsety;
	region.imageExtent.width = width;
	region.imageExtent.height = height;
	region.imageExtent.depth = 1;
	vkCmdCopyBufferToImage(cmd, stagingBuffer, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
		0, NULL, 0, NULL, 1, &barrier);

	vkEndCommandBuffer(cmd);
	if (VK_SubmitImmediate(cmd)) {
		slot->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		result = true;
	}

	vkFreeCommandBuffers(vk_options.logicalDevice, vk_options.commandPool, 1, &cmd);
	vkFreeMemory(vk_options.logicalDevice, stagingMemory, NULL);
	vkDestroyBuffer(vk_options.logicalDevice, stagingBuffer, NULL);

	return result;
}

/* ------------------------------------------------------------------ */

void VK_TextureCreate2D(texture_ref* texture, int width, int height, const char* name, qbool is_lightmap)
{
	(void)is_lightmap;

	if (width <= 0) width = 8;
	if (height <= 0) height = 8;

	/* Not yet initialised (textures may be allocated before the Vulkan
	 * device exists); the caller treats the texture as invalid. */
	if (vk_options.logicalDevice == VK_NULL_HANDLE) {
		return;
	}

	/* When called from R_TextureAllocateSlot the game-side slot is already
	 * allocated; otherwise allocate one here. */
	if (texture->index == 0) {
		gltexture_t* glt = R_NextTextureSlot(texture_type_2d);

		if (!glt) {
			return;
		}
		*texture = glt->reference;
	}

	VK_TextureEnsureImage(*texture, width, height, name);
}

void VK_TexturesCreate(r_texture_type_id type, int n, texture_ref* textures)
{
	int i;

	for (i = 0; i < n; ++i) {
		gltexture_t* glt = R_NextTextureSlot(type);

		if (!glt) {
			textures[i].index = 0;
			continue;
		}
		textures[i] = glt->reference;
		VK_TextureCreate2D(&textures[i], 8, 8, NULL, false);
	}
}

void VK_TextureDelete(texture_ref texture)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);

	if (!slot) {
		return;
	}

	VK_TextureDestroyResources(slot);
}

/* ------------------------------------------------------------------ */

void VK_TextureReplaceSubImageRGBA(texture_ref ref, int offsetx, int offsety, int width, int height, byte* buffer)
{
	vk_texture_t* slot = VK_TextureFindSlot(ref);

	if (!slot || !buffer || width <= 0 || height <= 0 || offsetx < 0 || offsety < 0) {
		return;
	}

	/* Create the image on first upload, or grow it if a larger full upload
	 * arrives after the placeholder 8x8 creation. */
	if (!slot->image || offsetx + width > slot->width || offsety + height > slot->height) {
		int new_width = max(slot->width, offsetx + width);
		int new_height = max(slot->height, offsety + height);

		if (!VK_TextureEnsureImage(ref, new_width, new_height, gltextures[ref.index].identifier)) {
			return;
		}
		slot = &vk_textures[ref.index];
	}

	VK_TextureUploadRegion(slot, offsetx, offsety, width, height, buffer);
}

void VK_TextureSetFiltering(texture_ref texture, texture_minification_id minification_filter, texture_magnification_id magnification_filter)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);

	if (!slot) {
		return;
	}
	slot->minification = minification_filter;
	slot->magnification = magnification_filter;
}

void VK_TextureSetAnisotropy(texture_ref texture, int anisotropy)
{
	(void)texture; (void)anisotropy;
}

void VK_TextureWrapModeClamp(texture_ref tex)
{
	(void)tex;
}

void VK_TextureMipmapGenerate(texture_ref texture)
{
	(void)texture;
}

void VK_TextureLoadCubemapFace(texture_ref cubemap, r_cubemap_direction_id direction, const byte* data, int width, int height)
{
	/* TODO: cubemap uploads */
	(void)cubemap; (void)direction; (void)data; (void)width; (void)height;
}

qbool VK_TextureIsUnitBound(int unit, texture_ref texture)
{
	(void)unit; (void)texture;

	return false;
}

qbool VK_TextureUnitBind(int unit, texture_ref texture)
{
	(void)unit; (void)texture;

	return false;
}

void VK_TextureUnitMultiBind(int first_unit, int num_textures, texture_ref* textures)
{
	(void)first_unit; (void)num_textures; (void)textures;
}

void VK_TextureGet(texture_ref tex, int buffer_size, byte* buffer, int bpp)
{
	vk_texture_t* slot = VK_TextureFindSlot(tex);
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkCommandBufferAllocateInfo cmdAllocInfo = { 0 };
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkCommandBufferBeginInfo beginInfo = { 0 };
	VkImageMemoryBarrier barrier = { 0 };
	VkBufferImageCopy region = { 0 };
	VkBuffer readbackBuffer = VK_NULL_HANDLE;
	VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
	VkDeviceSize size;
	void* mapped = NULL;
	uint32_t i;
	qbool ok = false;

	(void)bpp;

	if (!buffer || buffer_size <= 0) {
		return;
	}
	if (!slot || !slot->image || vk_options.logicalDevice == VK_NULL_HANDLE ||
		vk_options.commandPool == VK_NULL_HANDLE || slot->width <= 0 || slot->height <= 0) {
		memset(buffer, 0, buffer_size);
		return;
	}

	size = (VkDeviceSize)slot->width * slot->height * 4;
	if (size > (VkDeviceSize)buffer_size) {
		size = buffer_size;
	}

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &readbackBuffer) != VK_SUCCESS) {
		memset(buffer, 0, buffer_size);
		return;
	}

	vkGetBufferMemoryRequirements(vk_options.logicalDevice, readbackBuffer, &memRequirements);
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memRequirements.memoryTypeBits & (1u << i)) &&
			(memoryProperties.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
			(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
			break;
		}
	}
	if (i == memoryProperties.memoryTypeCount) {
		i = 0;
	}

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	memAllocInfo.allocationSize = memRequirements.size;
	memAllocInfo.memoryTypeIndex = i;
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &readbackMemory) != VK_SUCCESS) {
		vkDestroyBuffer(vk_options.logicalDevice, readbackBuffer, NULL);
		memset(buffer, 0, buffer_size);
		return;
	}
	vkBindBufferMemory(vk_options.logicalDevice, readbackBuffer, readbackMemory, 0);

	cmdAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cmdAllocInfo.commandPool = vk_options.commandPool;
	cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cmdAllocInfo.commandBufferCount = 1;
	if (vkAllocateCommandBuffers(vk_options.logicalDevice, &cmdAllocInfo, &cmd) != VK_SUCCESS) {
		vkFreeMemory(vk_options.logicalDevice, readbackMemory, NULL);
		vkDestroyBuffer(vk_options.logicalDevice, readbackBuffer, NULL);
		memset(buffer, 0, buffer_size);
		return;
	}

	beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &beginInfo);

	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = slot->layout;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = slot->image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	barrier.srcAccessMask = (slot->layout == VK_IMAGE_LAYOUT_UNDEFINED) ? 0 : VK_ACCESS_SHADER_READ_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(cmd,
		(slot->layout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);

	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1;
	region.imageExtent.width = slot->width;
	region.imageExtent.height = slot->height;
	region.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer, 1, &region);

	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
		0, NULL, 0, NULL, 1, &barrier);

	vkEndCommandBuffer(cmd);
	if (VK_SubmitImmediate(cmd)) {
		slot->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		if (vkMapMemory(vk_options.logicalDevice, readbackMemory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS) {
			memcpy(buffer, mapped, (size_t)size);
			vkUnmapMemory(vk_options.logicalDevice, readbackMemory);
			ok = true;
		}
	}

	vkFreeCommandBuffers(vk_options.logicalDevice, vk_options.commandPool, 1, &cmd);
	vkFreeMemory(vk_options.logicalDevice, readbackMemory, NULL);
	vkDestroyBuffer(vk_options.logicalDevice, readbackBuffer, NULL);

	if (!ok) {
		memset(buffer, 0, buffer_size);
	}
}

void VK_TextureInitialiseState(void)
{
}

#endif // #ifdef RENDERER_OPTION_VULKAN
