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

// vk_draw.c
// - 2D draw path (HUD images, rectangles) for Vulkan
//   NOTE: partially implemented - see TODO in this file.

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"

#include "vk_local.h"
#include "glm_draw.h"
#include "r_matrix.h"
#include "draw.h"

extern float cachedMatrix[16];
extern float overall_alpha;

/* --------------------------------------------------------------------- */

#define VK_HUD_MAX_DRAWS MAX_MULTI_IMAGE_BATCH
#define VK_HUD_VERTICES_COUNT (sizeof(vk_hud_vertices) / sizeof(vk_hud_vertices[0]))

/* Two triangles per image: a triangle strip would connect one image's quad
 * to the next one, producing diagonal slivers between unrelated images. */
static vk_hud_vertex_t vk_hud_vertices[MAX_MULTI_IMAGE_BATCH * 6];
static uint32_t vk_hud_vertex_count;
vk_hud_draw_t vk_hud_draws[MAX_MULTI_IMAGE_BATCH];
uint32_t vk_hud_draw_count;

/* --------------------------------------------------------------------- */

static qbool VK_HudAllocateDeviceMemory(VkDeviceMemory* memory, VkDeviceSize size)
{
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	uint32_t i;

	vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);

	for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
		if ((memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0) {
			break;
		}
	}
	if (i == memoryProperties.memoryTypeCount) {
		Con_Printf("vulkan: no host-visible memory type available for HUD vertex buffer\n");
		return false;
	}

	memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	memAllocInfo.allocationSize = size;
	memAllocInfo.memoryTypeIndex = i;

	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, memory) != VK_SUCCESS) {
		return false;
	}

	return true;
}

static qbool VK_HudEnsureVertexBuffer(void)
{
	VkBufferCreateInfo bufferInfo = { 0 };

	if (vk_options.hudVertexBuffer != VK_NULL_HANDLE) {
		return true;
	}

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = sizeof(vk_hud_vertices);
	bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &vk_options.hudVertexBuffer) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create HUD vertex buffer\n");
		return false;
	}

	if (!VK_HudAllocateDeviceMemory(&vk_options.hudVertexMemory, bufferInfo.size)) {
		vkDestroyBuffer(vk_options.logicalDevice, vk_options.hudVertexBuffer, NULL);
		vk_options.hudVertexBuffer = VK_NULL_HANDLE;
		return false;
	}

	if (vkBindBufferMemory(vk_options.logicalDevice, vk_options.hudVertexBuffer, vk_options.hudVertexMemory, 0) != VK_SUCCESS) {
		vkDestroyBuffer(vk_options.logicalDevice, vk_options.hudVertexBuffer, NULL);
		vk_options.hudVertexBuffer = VK_NULL_HANDLE;
		vkFreeMemory(vk_options.logicalDevice, vk_options.hudVertexMemory, NULL);
		vk_options.hudVertexMemory = VK_NULL_HANDLE;
		return false;
	}

	if (vkMapMemory(vk_options.logicalDevice, vk_options.hudVertexMemory, 0, VK_WHOLE_SIZE, 0, &vk_options.hudVertexMapped) != VK_SUCCESS) {
		vkDestroyBuffer(vk_options.logicalDevice, vk_options.hudVertexBuffer, NULL);
		vkFreeMemory(vk_options.logicalDevice, vk_options.hudVertexMemory, NULL);
		vk_options.hudVertexBuffer = VK_NULL_HANDLE;
		vk_options.hudVertexMemory = VK_NULL_HANDLE;
		vk_options.hudVertexMapped = NULL;
		return false;
	}

	return true;
}

/* --------------------------------------------------------------------- */

void VK_HudResetFrame(void)
{
	vk_hud_vertex_count = 0;
	vk_hud_draw_count = 0;
}

void VK_HudPushDraw(texture_ref texture, uint32_t base_vertex, uint32_t vertex_count)
{
	if (vk_hud_draw_count >= VK_HUD_MAX_DRAWS || vertex_count == 0) {
		return;
	}
	vk_hud_draws[vk_hud_draw_count].texture = texture;
	vk_hud_draws[vk_hud_draw_count].base_vertex = base_vertex;
	vk_hud_draws[vk_hud_draw_count].vertex_count = vertex_count;
	vk_hud_draw_count++;
}

static qbool VK_HudImageFits(void)
{
	return vk_hud_vertex_count + 6 <= VK_HUD_VERTICES_COUNT &&
		imageData.imageCount < MAX_MULTI_IMAGE_BATCH;
}

/* --------------------------------------------------------------------- */

void VK_DrawImage(float x, float y, float width, float height, float tex_s, float tex_t, float tex_width, float tex_height, byte* color, int flags)
{
	float v1[4], v2[4], out1[4], out2[4];
	float alpha;
	vk_hud_vertex_t* verts;
	uint32_t base_vertex;
	int i;

	if (!VK_HudImageFits()) {
		Con_DPrintf("vulkan: HUD image batch full, dropping image\n");
		return;
	}

	/* Keep the vertex layout in sync with imageData.imageCount.  Text code
	 * can undo the last character (R_UndoLastCharacter) when clipping a
	 * string; writing at imageData.imageCount means the next image reuses
	 * that slot instead of leaving an orphaned quad behind. */
	base_vertex = (uint32_t)imageData.imageCount * 6;

	v1[0] = x; v1[1] = y; v1[2] = 0.0f; v1[3] = 1.0f;
	v2[0] = x + width; v2[1] = y + height; v2[2] = 0.0f; v2[3] = 1.0f;
	R_MultiplyVector(cachedMatrix, v1, out1);
	R_MultiplyVector(cachedMatrix, v2, out2);

	alpha = (color[3] * overall_alpha / 255.0f);

	verts = &vk_hud_vertices[base_vertex];
	/* Two triangles: TL, BL, TR and BL, BR, TR. */
	verts[0].pos[0] = out1[0]; verts[0].pos[1] = out1[1]; verts[0].tex[0] = tex_s;               verts[0].tex[1] = tex_t;
	verts[1].pos[0] = out1[0]; verts[1].pos[1] = out2[1]; verts[1].tex[0] = tex_s;               verts[1].tex[1] = tex_t + tex_height;
	verts[2].pos[0] = out2[0]; verts[2].pos[1] = out1[1]; verts[2].tex[0] = tex_s + tex_width; verts[2].tex[1] = tex_t;
	verts[3].pos[0] = out1[0]; verts[3].pos[1] = out2[1]; verts[3].tex[0] = tex_s;               verts[3].tex[1] = tex_t + tex_height;
	verts[4].pos[0] = out2[0]; verts[4].pos[1] = out2[1]; verts[4].tex[0] = tex_s + tex_width; verts[4].tex[1] = tex_t + tex_height;
	verts[5].pos[0] = out2[0]; verts[5].pos[1] = out1[1]; verts[5].tex[0] = tex_s + tex_width; verts[5].tex[1] = tex_t;

	for (i = 0; i < 6; ++i) {
		verts[i].colour[0] = (uint8_t)(color[0] * alpha);
		verts[i].colour[1] = (uint8_t)(color[1] * alpha);
		verts[i].colour[2] = (uint8_t)(color[2] * alpha);
		verts[i].colour[3] = (uint8_t)(color[3] * overall_alpha);
	}

	if (base_vertex + 6 > vk_hud_vertex_count) {
		vk_hud_vertex_count = base_vertex + 6;
	}
	++imageData.imageCount;
}

void VK_DrawRectangle(float x, float y, float width, float height, byte* color)
{
	texture_ref solid_texture;
	float s, t;
	byte solid_color[4];

	if (!VK_HudImageFits()) {
		return;
	}

	solid_color[0] = color[0]; solid_color[1] = color[1];
	solid_color[2] = color[2]; solid_color[3] = color[3];
	Atlas_SolidTextureCoordinates(&solid_texture, &s, &t);

	if (!R_LogCustomImageTypeWithTexture(imagetype_image, imageData.imageCount, solid_texture)) {
		return;
	}

	VK_DrawImage(x, y, width, height, s, t, 0, 0, solid_color, 0);
}

void VK_AdjustImages(int first, int last, float x_offset)
{
	int i, j;

	for (i = first; i < last; ++i) {
		for (j = 0; j < 6; ++j) {
			vk_hud_vertices[i * 6 + j].pos[0] += x_offset;
		}
	}
}

void VK_HudPrepareImages(void)
{
	if (vk_hud_vertex_count == 0) {
		return;
	}
	if (!VK_HudEnsureVertexBuffer()) {
		return;
	}
	memcpy(vk_options.hudVertexMapped, vk_hud_vertices, vk_hud_vertex_count * sizeof(vk_hud_vertices[0]));
}

void VK_HudDrawImages(texture_ref texture, int start, int end)
{
	if (start < 0 || end < start) {
		return;
	}

	/* start/end are image indexes, and every image contributes six vertices. */
	VK_HudPushDraw(texture, (uint32_t)start * 6, (uint32_t)(end - start + 1) * 6);
}

void VK_HudDrawComplete(void)
{
}

/* --- unused so far (WIP) --- */

void VK_HudPrepareCircles(void)
{
}

void VK_HudDrawCircles(texture_ref tex, int start, int end)
{
	(void)tex; (void)start; (void)end;
}

void VK_HudPreparePolygons(void)
{
}

void VK_HudDrawPolygons(texture_ref tex, int start, int end)
{
	(void)tex; (void)start; (void)end;
}

void VK_HudPrepareLines(void)
{
}

void VK_HudDrawLines(texture_ref ref, int start, int end)
{
	(void)ref; (void)start; (void)end;
}

#endif // #ifdef RENDERER_OPTION_VULKAN
