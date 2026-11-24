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
// - Vulkan texture creation/deletion
//   NOTE: pixel uploads (TextureReplaceSubImageRGBA, cubemap uploads, mipmaps)
//   are work in progress - see TODOs in this file.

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
	if (texture.index < 0 || texture.index >= MAX_GLTEXTURES) {
		return NULL;
	}

	return &vk_textures[texture.index];
}

VkImageView VK_TextureView(texture_ref texture)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);

	return slot ? slot->view : VK_NULL_HANDLE;
}

/* ------------------------------------------------------------------ */

void VK_TextureCreate2D(texture_ref* texture, int width, int height, const char* name, qbool is_lightmap)
{
	vk_texture_t* slot;
	VkImageCreateInfo imageInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkImageViewCreateInfo viewInfo = { 0 };
	VkSamplerCreateInfo samplerInfo = { 0 };
	uint32_t i;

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
		R_NextTextureSlot(texture_type_2d);
	}
	slot = &vk_textures[texture->index];

	imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	imageInfo.imageType = VK_IMAGE_TYPE_2D;
	imageInfo.extent.width = width;
	imageInfo.extent.height = height;
	imageInfo.extent.depth = 1;
	imageInfo.mipLevels = 1;
	imageInfo.arrayLayers = 1;
	imageInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
	imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
	imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
	imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateImage(vk_options.logicalDevice, &imageInfo, NULL, &slot->image) != VK_SUCCESS) {
		Con_Printf("vulkan: vkCreateImage failed for %s\n", name ? name : "(unnamed)");
		return;
	}

	vkGetImageMemoryRequirements(vk_options.logicalDevice, slot->image, &memRequirements);
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memRequirements.memoryTypeBits & (1 << i)) && (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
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
		return;
	}
	vkBindImageMemory(vk_options.logicalDevice, slot->image, slot->memory, 0);

	viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	viewInfo.image = slot->image;
	viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
	viewInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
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
		return;
	}

	samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	samplerInfo.magFilter = VK_FILTER_NEAREST;
	samplerInfo.minFilter = VK_FILTER_NEAREST;
	samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samplerInfo.borderColor = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
	vkCreateSampler(vk_options.logicalDevice, &samplerInfo, NULL, &slot->sampler);

	slot->width = width;
	slot->height = height;
	slot->reference = *texture;
	/* R_TextureValid() (used by the HUD/draw code) relies on the game-side
	 * texture metadata's texnum being non-zero; the Vulkan renderer has no
	 * GLuint, so use the image handle as its marker. */
	gltextures[texture->index].texnum = (unsigned int)(uintptr_t)slot->image;
}

void VK_TexturesCreate(r_texture_type_id type, int n, texture_ref* textures)
{
	int i;

	for (i = 0; i < n; ++i) {
		R_NextTextureSlot(type);
		VK_TextureCreate2D(&textures[i], 8, 8, NULL, false);
	}
}

void VK_TextureDelete(texture_ref texture)
{
	vk_texture_t* slot = VK_TextureFindSlot(texture);

	if (!slot || !slot->image) {
		return;
	}

	vkDestroySampler(vk_options.logicalDevice, slot->sampler, NULL);
	vkDestroyImageView(vk_options.logicalDevice, slot->view, NULL);
	vkDestroyImage(vk_options.logicalDevice, slot->image, NULL);
	vkFreeMemory(vk_options.logicalDevice, slot->memory, NULL);

	memset(slot, 0, sizeof(*slot));
}

/* ------------------------------------------------------------------ */

void VK_TextureReplaceSubImageRGBA(texture_ref ref, int offsetx, int offsety, int width, int height, byte* buffer)
{
	/* TODO: upload the pixel data to the VkImage
	 * (vkCmdCopyBufferToImage or vkUpdateImage recorded during the frame). */
	(void)ref; (void)offsetx; (void)offsety; (void)width; (void)height; (void)buffer;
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
	(void)tex; (void)buffer_size; (void)buffer; (void)bpp;
}

void VK_TextureInitialiseState(void)
{
}

#endif // #ifdef RENDERER_OPTION_VULKAN
