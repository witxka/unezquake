/*
Copyright (C) 2018 ezQuake team.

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

#ifndef EZQUAKE_VK_LOCAL_HEADER
#define EZQUAKE_VK_LOCAL_HEADER

#include "quakedef.h"
#include "r_state.h"
#include "glm_draw.h"
#include "r_texture.h"

#define EZ_VKFUNC_DECL_LOAD(instance, func) PFN_##func q##func = (PFN_##func)vkGetInstanceProcAddr(instance, #func)
#define EZ_VKFUNC_LOAD(instance, func) q##func = (PFN_##func)vkGetInstanceProcAddr(instance, #func)

// Used by the WIP vk_vao.c / vk_renderpass.c to zero-initialise Vulkan structs.
#define VK_InitialiseStructure(x) memset(&(x), 0, sizeof(x))

// vk_main.c
qbool VK_Initialise(SDL_Window* window);
void VK_Shutdown(r_shutdown_mode_t mode);
void VK_PopulateConfig(void);

// vk_instance.c
qbool VK_CreateInstance(SDL_Window* window, VkInstance* instance);

// vk_debug.c
void VK_ShutdownDebugCallback(VkInstance instance);
void VK_InitialiseDebugCallback(VkInstance instance);

// vk_physical_devices.c
qbool VK_SelectPhysicalDevice(VkInstance instance, VkSurfaceKHR surface);
uint32_t VK_PhysicalDeviceGraphicsQueueFamilyIndex(void);
uint32_t VK_PhysicalDeviceComputeQueueFamilyIndex(void);
uint32_t VK_PhysicalDevicePresentQueueFamilyIndex(void);
qbool VK_CreateLogicalDevice(VkInstance instance);

// vk_window_surface.c
qbool VK_CreateWindowSurface(SDL_Window* window, VkInstance instance, VkSurfaceKHR* surface);
void VK_DestroyWindowSurface(VkInstance instance, VkSurfaceKHR surface);

// vk_swapchain.c
qbool VK_CreateSwapChain(SDL_Window* window, VkInstance instance, VkSurfaceKHR surface);
void VK_DestroySwapChain(void);

// vk_blending.c
void VK_BlendingConfigure(VkPipelineColorBlendStateCreateInfo* info, VkPipelineColorBlendAttachmentState* blending, r_blendfunc_t func);

// Per-swapchain-image offscreen scene target used by gamma/contrast
// post-processing.  One target per swapchain image lets a frame's scene pass
// run without waiting for an earlier frame's post-process read of the same
// image.
typedef struct vk_post_process_target_s {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView imageView;
	VkFramebuffer sceneFramebuffer;
	VkFramebuffer clearFramebuffer;
	VkFramebuffer worldFramebuffer;
} vk_post_process_target_t;

// (common)
typedef struct vk_options_s {
	VkInstance instance;
	VkSurfaceKHR surface;

	VkPhysicalDevice physicalDevice;
	VkPhysicalDeviceFeatures physicalDeviceFeatures;
	VkPhysicalDeviceProperties physicalDeviceProperties;
	uint32_t physicalDeviceGraphicsQueueFamilyIndex;
	uint32_t physicalDeviceComputeQueueFamilyIndex;
	uint32_t physicalDevicePresentQueueFamilyIndex;
	VkPresentModeKHR physicalDevicePresentationMode;
	VkSurfaceFormatKHR physicalDeviceSurfaceFormat;
	VkSurfaceCapabilitiesKHR physicalDeviceSurfaceCapabilities;
	VkDevice logicalDevice;
	VkQueue graphicsQueue;
	VkQueue presentQueue;
	struct {
		VkSwapchainKHR handle;
		VkImage* images;
		VkImageView* imageViews;
		VkFramebuffer* framebuffers;
		VkExtent2D imageSize;
		int imageCount;
		qbool storageUsage;
	} swapChain;

	VkCommandPool commandPool;
	VkCommandBuffer* commandBuffers;

	VkSampler hudSampler;
	VkPipeline hudImagePipeline;
	VkPipelineLayout hudImagePipelineLayout;
	VkDescriptorPool hudDescriptorPool;
	VkDescriptorSetLayout hudDescriptorSetLayout;
	VkDescriptorSet hudDescriptorSet;

	VkBuffer hudVertexBuffer;
	VkDeviceMemory hudVertexMemory;
	void* hudVertexMapped;

	/* 3D world pipeline + per-frame vertex staging buffer (WIP).
	 * worldPipeline consumes compact position+texcoord vertices;
	 * worldAliasPipeline consumes interleaved vertices with a normal. */
	VkPipeline worldPipeline;
	VkPipeline worldAliasPipeline;
	VkPipeline outlinePipeline;
	VkPipeline worldNormalPipeline;
	VkPipelineLayout worldPipelineLayout;
	VkDescriptorSetLayout worldTextureSetLayout;
	VkDescriptorPool worldTextureDescriptorPool;
	VkBuffer worldVertexBuffer;
	VkDeviceMemory worldVertexMemory;
	void* worldVertexMapped;
	VkDeviceSize worldVertexCapacity;

	/* Interleaved position + texcoord + normal alias stream used when model
	 * outlines are active but world outlines (and their shared interleaved
	 * stream) are not.  Not allocated or uploaded otherwise. */
	VkBuffer aliasNormalVertexBuffer;
	VkDeviceMemory aliasNormalVertexMemory;
	void* aliasNormalVertexMapped;
	VkDeviceSize aliasNormalVertexCapacity;

	/* World normal/depth capture and screen-space edge outline
	 * (gl_outline & 2).  The capture is an MRT attachment of the first
	 * render pass; the outline samples it in the second pass. */
	VkFormat worldNormalsFormat;
	VkImage worldNormalsImage;
	VkDeviceMemory worldNormalsMemory;
	VkImageView worldNormalsImageView;
	VkFramebuffer* worldFramebuffers;
	VkPipeline worldOutlinePipeline;
	VkPipelineLayout worldOutlinePipelineLayout;
	VkDescriptorSetLayout worldOutlineSetLayout;
	VkDescriptorPool worldOutlineDescriptorPool;
	VkDescriptorSet worldOutlineDescriptorSet;

	/* Gamma/contrast post-processing.  While the effective values differ
	 * from the defaults, non-sRGB surfaces that support storage images
	 * apply the correction in place with a compute shader after rendering
	 * directly to the swapchain; other surfaces fall back to rendering the
	 * scene into per-swapchain-image offscreen colour targets and running a
	 * fullscreen post-process pass into the swapchain. */
	VkFormat postProcessFormat;
	vk_post_process_target_t* postProcessTargets;
	uint32_t postProcessTargetCount;
	VkFramebuffer* postProcessPresentFramebuffers;
	VkPipeline postProcessPipeline;
	VkPipelineLayout postProcessPipelineLayout;
	VkDescriptorSetLayout postProcessSetLayout;
	VkDescriptorPool postProcessDescriptorPool;
	VkDescriptorSet* postProcessDescriptorSets;
	qbool postProcessAvailable;
	VkPipeline postProcessComputePipeline;
	VkPipelineLayout postProcessComputePipelineLayout;
	VkDescriptorSetLayout postProcessComputeSetLayout;
	VkDescriptorPool postProcessComputeDescriptorPool;
	VkDescriptorSet* postProcessComputeDescriptorSets;
	qbool postProcessComputeAvailable;

	/* 3D sprites/particles; share the world pipeline layout and texture set
	 * layout, but need vertex colours and different blending/depth state. */
	VkPipeline particlePipeline;
	VkPipeline particleMultiplyPipeline;
	VkPipeline particleAdditivePipeline;

	/* Depth buffer (recreated with the swapchain) */
	VkImage depthImage;
	VkDeviceMemory depthMemory;
	VkImageView depthImageView;
	VkFormat depthFormat;

	VkSemaphore hudAcquireSemaphore;

	/* Implementation note: the 2D "image" draw path below is used for HUD
	 * sprites/text/rectangles; the 3D world path (va_brushmodel etc.) is WIP. */
} vk_options_t;

extern vk_options_t vk_options;

// 2D vertex: pos (transformed by the game's 2D matrix), texture coords, colour
typedef struct vk_hud_vertex_s {
	float pos[2];
	float tex[2];
	uint8_t colour[4];
} vk_hud_vertex_t;

typedef struct vk_hud_draw_s {
	texture_ref texture;
	uint32_t base_vertex;   /* first vertex in vk_options.hudVertexBuffer */
	uint32_t vertex_count;
} vk_hud_draw_t;

// 3D world vertex: world-space position + diffuse texture coordinates
// (lightmap sampling is not wired up yet)
typedef struct vk_world_vertex_s {
	float position[3];
	float texcoord[2];
} vk_world_vertex_t;

// Interleaved position + texcoord + normal vertex used by the world-outline
// capture pass and by alias models when model outlines are active.
typedef struct vk_world_normal_vertex_s {
	float position[3];
	float texcoord[2];
	float normal[3];
} vk_world_normal_vertex_t;

// 3D sprite/particle vertex: position + texture coords + per-vertex colour
typedef struct vk_particle_vertex_s {
	float position[3];
	float texcoord[2];
	uint8_t colour[4];
} vk_particle_vertex_t;

extern uint32_t vk_hud_draw_count;
extern vk_hud_draw_t vk_hud_draws[MAX_MULTI_IMAGE_BATCH];

// vk_draw.c
void VK_HudResetFrame(void);
void VK_HudPushDraw(texture_ref texture, uint32_t base_vertex, uint32_t vertex_count);

// vk_draw.c
void VK_DrawImage(float x, float y, float width, float height, float tex_s, float tex_t, float tex_width, float tex_height, byte* color, int flags);
void VK_DrawRectangle(float x, float y, float width, float height, byte* color);
void VK_AdjustImages(int first, int last, float x_offset);

// vk_md3.c
void VK_DrawAlias3Model(entity_t* ent, qbool outline, qbool additive_pass);

// vk_lightmaps.c
void VK_UploadLightmap(int textureUnit, int lightmapnum);
void VK_CreateLightmapTextures(void);
void VK_BuildLightmap(int lightmapnum);

// vk_texture.c
void VK_TextureCreate2D(texture_ref* texture, int width, int height, const char* name, qbool is_lightmap);
void VK_TexturesCreate(r_texture_type_id type, int count, texture_ref* texture);
void VK_TextureGet(texture_ref tex, int buffer_size, byte* buffer, int bpp);
void VK_TextureDelete(texture_ref texture);
qbool VK_TextureUnitBind(int unit, texture_ref texture);
qbool VK_TextureIsUnitBound(int unit, texture_ref texture);
void VK_TextureUnitMultiBind(int first_unit, int num_textures, texture_ref* textures);
void VK_TextureMipmapGenerate(texture_ref texture);
void VK_TextureWrapModeClamp(texture_ref tex);
void VK_TextureSetFiltering(texture_ref texture, texture_minification_id minification_filter, texture_magnification_id magnification_filter);
void VK_TextureReplaceSubImageRGBA(texture_ref ref, int offsetx, int offsety, int width, int height, byte* buffer);
VkDescriptorSet VK_TextureDescriptorSet(texture_ref texture);

// vk_buffers.c
void VK_InitialiseBufferHandling(api_buffers_t* api);
VkBuffer VK_BufferHandle(r_buffer_id id);

// vk_graphics_pipeline.c
qbool VK_CreateGraphicsPipelines(void);
qbool VK_CreateWorldPipeline(void);
qbool VK_CreateWorldOutlinePipeline(void);
qbool VK_CreateParticlePipelines(void);
qbool VK_CreatePostProcessPipeline(void);
void VK_DestroyPostProcessPipeline(void);
qbool VK_CreatePostProcessComputePipeline(void);
void VK_DestroyPostProcessComputePipeline(void);

// vk_main.c
qbool VK_Initialise(SDL_Window* window);
void VK_Shutdown(r_shutdown_mode_t mode);
void VK_Present(void);
void VK_DrawWorld(void);
void VK_DrawBrushModel(entity_t* ent, qbool polygonOffset, qbool caustics);
qbool VK_CreateCommandBuffers(void);

// vk_vao.c
void VK_DeleteVAOs(void);
void VK_GenVertexArray(r_vao_id vao, const char* name);
void VK_BindVertexArray(r_vao_id vao);
qbool VK_VertexArrayCreated(r_vao_id vao);
qbool VK_InitialiseVAOHandling(void);

void VK_FillRendererAPI(void);

void VK_PrintGfxInfo(void);

// vk_graphics_pipeline.c
qbool VK_CreateGraphicsPipelines(void);

// vk_renderpass.c
typedef enum {
	vk_renderpass_none,
	vk_renderpass_main_clear,
	vk_renderpass_world_normals,

	/* Attachment-compatible variants that leave the scene colour readable
	 * for the gamma/contrast post-process pass. */
	vk_renderpass_offscreen_none,
	vk_renderpass_offscreen_main_clear,
	vk_renderpass_offscreen_world_normals,
	vk_renderpass_present,

	vk_renderpass_count
} vk_renderpass_id;
qbool VK_RenderPassCreate(vk_renderpass_id id);
VkRenderPass VK_RenderPassGet(vk_renderpass_id id);
void VK_RenderPassDelete(void);
qbool VK_CreateDepthResources(void);
void VK_DestroyDepthResources(void);
qbool VK_CreateWorldNormalsResources(void);
void VK_DestroyWorldNormalsResources(void);
qbool VK_CreatePostProcessResources(void);
void VK_DestroyPostProcessResources(void);

// vk_main.c
qbool VK_Initialise(SDL_Window* window);
void VK_Shutdown(r_shutdown_mode_t mode);
void VK_Present(void);
qbool VK_CreateCommandBuffers(void);
qbool VK_CreateFramebuffers(void);
qbool VK_CreateSampler(void);

// vk_texture.c
VkImageView VK_TextureView(texture_ref texture);

#endif
