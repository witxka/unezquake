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

// vk_buffers.c
// - Vulkan buffer handling (implements the api_buffers_t interface from r_buffers.h)
//   Buffers are host-visible/mapped so Update()/UpdateSection() can memcpy into them.
//   Real device-local memory is a TODO.

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"

#include "vk_local.h"
#include "r_local.h"
#include "r_buffers.h"

#define VK_MAX_BUFFERS 256

typedef struct vk_buffer_s {
	VkBuffer handle;
	VkDeviceMemory memory;
	VkDeviceSize size;
	void* map;
} vk_buffer_t;

static vk_buffer_t vk_buffer_arr[VK_MAX_BUFFERS];

static vk_buffer_t* VK_BufferSlot(r_buffer_id id)
{
	if (id < 0 || id >= VK_MAX_BUFFERS) {
		return NULL;
	}

	return &vk_buffer_arr[id];
}

static void VK_BufferDelete(r_buffer_id id)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	if (!buf || !buf->handle) {
		return;
	}
	if (buf->map) {
		vkUnmapMemory(vk_options.logicalDevice, buf->memory);
		buf->map = NULL;
	}
	vkDestroyBuffer(vk_options.logicalDevice, buf->handle, NULL);
	if (buf->memory) {
		vkFreeMemory(vk_options.logicalDevice, buf->memory, NULL);
	}
	memset(buf, 0, sizeof(*buf));
}

static VkBufferUsageFlags VK_BufferUsageForType(buffertype_t type)
{
	switch (type) {
		case buffertype_vertex:
			return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
		case buffertype_index:
			return VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
		case buffertype_indirect:
			return VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
		case buffertype_storage:
			return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
		case buffertype_uniform:
			return VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		case buffertype_unknown:
		case buffertype_count:
			break;
	}

	assert(false);
	Sys_Error("Invalid buffertype passed to VK_BufferUsage(%d)", type);
	return 0;
}

static qbool VK_BufferCreate(r_buffer_id id, buffertype_t type, const char* name, int size, void* data, bufferusage_t usage)
{
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryRequirements memRequirements;
	vk_buffer_t* buf = VK_BufferSlot(id);
	uint32_t i;

	if (!buf) {
		return false;
	}
	if (size <= 0) {
		size = 1;
	}

	VK_BufferDelete(id);

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = VK_BufferUsageForType(type);
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &buf->handle) != VK_SUCCESS) {
		return false;
	}

	vkGetBufferMemoryRequirements(vk_options.logicalDevice, buf->handle, &memRequirements);
	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memRequirements.memoryTypeBits & (1 << i)) && (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
			break;
		}
	}
	if (i == memoryProperties.memoryTypeCount) {
		i = 0;
	}

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	memAllocInfo.allocationSize = memRequirements.size;
	memAllocInfo.memoryTypeIndex = i;
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &buf->memory) != VK_SUCCESS) {
		vkDestroyBuffer(vk_options.logicalDevice, buf->handle, NULL);
		buf->handle = VK_NULL_HANDLE;
		return false;
	}
	if (vkBindBufferMemory(vk_options.logicalDevice, buf->handle, buf->memory, 0) != VK_SUCCESS) {
		VK_BufferDelete(id);
		return false;
	}

	if (vkMapMemory(vk_options.logicalDevice, buf->memory, 0, VK_WHOLE_SIZE, 0, &buf->map) != VK_SUCCESS) {
		buf->map = NULL;
	}
	buf->size = size;

	if (data && buf->map) {
		memcpy(buf->map, data, size);
	}

	return true;
}

static size_t VK_BufferSize(r_buffer_id id)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	return buf && buf->handle ? (size_t)buf->size : 0;
}

static uintptr_t VK_BufferOffset(r_buffer_id id)
{
	/* The Vulkan buffers are suballocated nowhere; offset is 0 for now. */
	return 0;
}

static qbool VK_BufferIsValid(r_buffer_id id)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	return buf && buf->handle != VK_NULL_HANDLE;
}

VkBuffer VK_BufferHandle(r_buffer_id id)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	return buf ? buf->handle : VK_NULL_HANDLE;
}

static void VK_BufferUpdate(r_buffer_id id, int size, void* data)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	if (!buf || !buf->map || !data || size <= 0) {
		return;
	}
	memcpy(buf->map, data, size);
}

static void VK_BufferUpdateSection(r_buffer_id id, ptrdiff_t offset, int size, const void* data)
{
	vk_buffer_t* buf = VK_BufferSlot(id);

	if (!buf || !buf->map || !data || size <= 0) {
		return;
	}
	memcpy((byte*)buf->map + offset, data, size);
}

static void VK_BufferBind(r_buffer_id id)
{
	(void)id;
}

static void VK_BufferBindBase(r_buffer_id id, unsigned int index)
{
	(void)id; (void)index;
}

static void VK_BufferBindRange(r_buffer_id id, unsigned int index, ptrdiff_t offset, int size)
{
	(void)id; (void)index; (void)offset; (void)size;
}

static void VK_BufferUnBind(buffertype_t type)
{
	(void)type;
}

static void VK_BufferEnsureSize(r_buffer_id id, int size)
{
	(void)id; (void)size;
}

static void VK_BufferResize(r_buffer_id id, int size, void* data)
{
	/* Growing is WIP; recreate if smaller is acceptable, otherwise fail. */
	if (size <= (int)VK_BufferSize(id)) {
		VK_BufferUpdate(id, size, data);
	}
}

static qbool VK_BufferReady(void)
{
	return true;
}

static void VK_BufferStartFrame(void)
{
}

static void VK_BufferEndFrame(void)
{
}

static void VK_BufferSetElementArray(r_buffer_id id)
{
	(void)id;
}

void VK_BufferShutdown(void);

void VK_InitialiseBufferHandling(api_buffers_t* api)
{
	memset(api, 0, sizeof(*api));

	api->StartFrame = VK_BufferStartFrame;
	api->EndFrame = VK_BufferEndFrame;
	api->FrameReady = VK_BufferReady;

	api->Size = VK_BufferSize;
	api->Create = VK_BufferCreate;
	api->BufferOffset = VK_BufferOffset;

	api->Bind = VK_BufferBind;
	api->BindBase = VK_BufferBindBase;
	api->BindRange = VK_BufferBindRange;
	api->UnBind = VK_BufferUnBind;

	api->Update = VK_BufferUpdate;
	api->UpdateSection = VK_BufferUpdateSection;
	api->Resize = VK_BufferResize;
	api->EnsureSize = VK_BufferEnsureSize;

	api->IsValid = VK_BufferIsValid;
	api->SetElementArray = VK_BufferSetElementArray;
	api->Shutdown = VK_BufferShutdown;
}

void VK_BufferShutdown(void)
{
	int i;

	for (i = 0; i < VK_MAX_BUFFERS; ++i) {
		VK_BufferDelete((r_buffer_id)i);
	}
}

#endif // #ifdef RENDERER_OPTION_VULKAN
