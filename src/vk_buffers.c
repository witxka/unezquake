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
//   NOTE: partially implemented - real VkBuffer creation is a work in progress.

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"

#include "vk_local.h"
#include "r_local.h"
#include "r_buffers.h"

typedef struct vk_buffer_s {
	VkBuffer handle;
} vk_buffer_t;

static vk_buffer_t bufferData[64];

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

static void VK_BufferStartFrame(void)
{
}

static void VK_BufferEndFrame(void)
{
}

static qbool VK_BufferReady(void)
{
	return true;
}

static qbool VK_BufferCreate(r_buffer_id id, buffertype_t type, const char* name, int size, void* data, bufferusage_t usage)
{
	// Use the requested buffer type so the helper above stays referenced.
	VK_BufferUsageForType(type);

	// TODO: allocate a real VkBuffer (vkCreateBuffer + memory + vkBindBufferMemory)
	//       and record it in bufferData[id].
	return false;
}

static void VK_BufferEnsureSize(r_buffer_id id, int size)
{
}

static void VK_BufferInitialiseState(void)
{
	memset(bufferData, 0, sizeof(bufferData));
}

static size_t VK_BufferSize(r_buffer_id id)
{
	return 0;
}

static uintptr_t VK_BufferOffset(r_buffer_id id)
{
	return 0;
}

static void VK_BufferBind(r_buffer_id id)
{
}

static void VK_BufferBindBase(r_buffer_id id, unsigned int index)
{
}

static void VK_BufferBindRange(r_buffer_id id, unsigned int index, ptrdiff_t offset, int size)
{
}

static void VK_BufferUnBind(buffertype_t type)
{
}

static void VK_BufferUpdate(r_buffer_id id, int size, void* data)
{
}

static void VK_BufferUpdateSection(r_buffer_id id, ptrdiff_t offset, int size, const void* data)
{
}

static void VK_BufferResize(r_buffer_id id, int size, void* data)
{
}

static qbool VK_BufferIsValid(r_buffer_id id)
{
	return false;
}

static void VK_BufferSetElementArray(r_buffer_id id)
{
	return;
}

static void VK_BufferShutdown(void)
{
	return;
}

#ifdef WITH_RENDERING_TRACE
static void VK_PrintBufferState(FILE* output, int depth)
{
}
#endif

void VK_InitialiseBufferHandling(api_buffers_t* api)
{
	memset(api, 0, sizeof(*api));

	api->InitialiseState = VK_BufferInitialiseState;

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

#ifdef WITH_RENDERING_TRACE
	api->PrintState = VK_PrintBufferState;
#endif
}

#endif // #ifdef RENDERER_OPTION_VULKAN
