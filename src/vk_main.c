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

// vk_main.c
// - Main entry point for Vulkan

#ifdef RENDERER_OPTION_VULKAN

#include <vulkan/vulkan.h>
#include "quakedef.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "vk_local.h"
#include "tr_types.h"
#include "r_renderer.h"
#include "r_matrix.h"
#include "r_aliasmodel.h"
#include "rulesets.h"
#include "gl_framebuffer.h"
#include "r_texture.h"
#include "r_brushmodel_sky.h"
#include "r_sprite3d.h"
#include "r_sprite3d_internal.h"
#include "glsl/constants.glsl"

vk_options_t vk_options;

static VkCommandBuffer vk_current_cmd;

/* ------------------------------------------------------------------ */
/* 3D world draw path (WIP)                                            */
/*                                                                     */
/* renderer.DrawWorld() runs while the engine is in its 3D state, but   */
/* the Vulkan render pass only begins in VK_Present() (at swap time),   */
/* by which point the matrices have been switched to 2D.  So the world  */
/* is converted to triangles here (with the 3D MVP captured) and the    */
/* actual Vulkan draw is replayed in VK_Present().                      */

extern texture_t* R_TextureAnimation(entity_t* ent, texture_t* base);
extern float R_FarPlaneZ(void);
extern qbool R_OldGammaBehaviour(void);
extern cvar_t gl_clear;
extern cvar_t vid_software_palette;
extern float clearColor[3];
extern float vid_gamma;
static qbool VK_WorldOutlineEnabled(void);
static qbool VK_FormatIsSRGB(VkFormat format);

typedef struct vk_world_draw_s {
	texture_ref texture;
	uint32_t first_vertex;
	uint32_t vertex_count;
	int surface_type;
} vk_world_draw_t;

static vk_world_vertex_t* vk_world_vertices;
static size_t vk_world_vertex_count;
static size_t vk_world_vertex_capacity;
static vk_world_normal_vertex_t* vk_world_normal_vertices;
static size_t vk_world_normal_vertex_capacity;
static qbool vk_world_normals_needed;
static vk_world_draw_t* vk_world_draws;
static size_t vk_world_draw_count;
static size_t vk_world_draw_capacity;
static float vk_world_mvp[16];
static float vk_world_far_z;

typedef struct vk_brush_draw_s {
	texture_ref texture;
	uint32_t first_vertex;
	uint32_t vertex_count;
	float mvp[16];
} vk_brush_draw_t;

static vk_world_vertex_t* vk_brush_vertices;
static size_t vk_brush_vertex_count;
static size_t vk_brush_vertex_capacity;
static vk_world_normal_vertex_t* vk_brush_normal_vertices;
static size_t vk_brush_normal_vertex_capacity;
static vk_brush_draw_t* vk_brush_draws;
static size_t vk_brush_draw_count;
static size_t vk_brush_draw_capacity;

static inline void VK_BrushEmitTriangle(const float* v0, const float* v1, const float* v2)
{
	vk_world_vertex_t* out;

	if (vk_brush_vertex_count + 3 > vk_brush_vertex_capacity) {
		size_t new_capacity = max(vk_brush_vertex_capacity * 2, 4096);
		vk_brush_vertices = Q_realloc(vk_brush_vertices, new_capacity * sizeof(vk_brush_vertices[0]));
		vk_brush_vertex_capacity = new_capacity;
	}

	out = vk_brush_vertices + vk_brush_vertex_count;
	VectorCopy(v0, out[0].position);
	VectorCopy(v1, out[1].position);
	VectorCopy(v2, out[2].position);
	out[0].texcoord[0] = v0[3]; out[0].texcoord[1] = v0[4];
	out[1].texcoord[0] = v1[3]; out[1].texcoord[1] = v1[4];
	out[2].texcoord[0] = v2[3]; out[2].texcoord[1] = v2[4];
	vk_brush_vertex_count += 3;
}

static inline void VK_BrushEmitTriangleNormal(const float* v0, const float* v1, const float* v2, const float* normal)
{
	vk_world_normal_vertex_t* out;

	if (vk_brush_vertex_count + 3 > vk_brush_normal_vertex_capacity) {
		size_t new_capacity = max(vk_brush_normal_vertex_capacity * 2, 4096);
		vk_brush_normal_vertices = Q_realloc(vk_brush_normal_vertices,
			new_capacity * sizeof(vk_brush_normal_vertices[0]));
		vk_brush_normal_vertex_capacity = new_capacity;
	}

	out = vk_brush_normal_vertices + vk_brush_vertex_count;
	VectorCopy(v0, out[0].position);
	VectorCopy(v1, out[1].position);
	VectorCopy(v2, out[2].position);
	VectorCopy(normal, out[0].normal);
	VectorCopy(normal, out[1].normal);
	VectorCopy(normal, out[2].normal);
	out[0].texcoord[0] = v0[3]; out[0].texcoord[1] = v0[4];
	out[1].texcoord[0] = v1[3]; out[1].texcoord[1] = v1[4];
	out[2].texcoord[0] = v2[3]; out[2].texcoord[1] = v2[4];
	vk_brush_vertex_count += 3;
}

static void VK_BrushAddDraw(texture_ref texture, size_t first_vertex, const float* mvp)
{
	vk_brush_draw_t* draw;

	if (vk_brush_vertex_count == first_vertex) {
		return;
	}

	if (vk_brush_draw_count + 1 > vk_brush_draw_capacity) {
		size_t new_capacity = max(vk_brush_draw_capacity * 2, 256);
		vk_brush_draws = Q_realloc(vk_brush_draws, new_capacity * sizeof(vk_brush_draws[0]));
		vk_brush_draw_capacity = new_capacity;
	}

	draw = &vk_brush_draws[vk_brush_draw_count++];
	draw->texture = texture;
	draw->first_vertex = (uint32_t)first_vertex;
	draw->vertex_count = (uint32_t)(vk_brush_vertex_count - first_vertex);
	memcpy(draw->mvp, mvp, sizeof(draw->mvp));
}

typedef struct vk_alias_outline_style_s {
	float colour[4];       /* rgb = colour, w = use player colours */
	float top_colour[4];   /* w = view-weapon model (always top colour) */
	float bottom_colour[4];
} vk_alias_outline_style_t;

typedef struct vk_alias_outline_constants_s {
	float mvp[16];
	float colour[4];
	float top_colour[4];
	float bottom_colour[4];
} vk_alias_outline_constants_t;

/* Mode values for the shared world/alias fragment shader.  World, brush
 * and particle-compatible draws use plain texture sampling; custom alias
 * models either tint the sampled texture or replace it with a flat colour. */
enum {
	vk_world_mode_texture = 0,
	vk_world_mode_colour,
	vk_world_mode_tinted
};

typedef struct vk_alias_draw_s {
	texture_ref texture;
	uint32_t first_vertex;
	uint32_t vertex_count;
	float mvp[16];
	float colour[4];
	float mode;
	qbool outline;
	float outline_scale;
	entity_t* entity;      /* set on outline requests and their source draw */
	vk_alias_outline_style_t outline_style;
} vk_alias_draw_t;

static vk_world_vertex_t* vk_alias_vertices;
static size_t vk_alias_vertex_count;
static size_t vk_alias_vertex_capacity;
static vk_world_normal_vertex_t* vk_alias_normal_vertices;
static size_t vk_alias_normal_capacity;
static qbool vk_alias_normals_needed;
static vk_alias_draw_t* vk_alias_draws;
static size_t vk_alias_draw_count;
static size_t vk_alias_draw_capacity;

static void VK_AliasEnsureVertexCapacity(void)
{
	if (vk_alias_vertex_count + 1 > vk_alias_vertex_capacity) {
		size_t new_capacity = max(vk_alias_vertex_capacity * 2, 4096);
		vk_alias_vertices = Q_realloc(vk_alias_vertices, new_capacity * sizeof(vk_alias_vertices[0]));
		vk_alias_vertex_capacity = new_capacity;
	}
}

static void VK_AliasEmitVertex(const float* position, const float* texcoord)
{
	vk_world_vertex_t* out;

	VK_AliasEnsureVertexCapacity();
	out = vk_alias_vertices + vk_alias_vertex_count++;
	VectorCopy(position, out->position);
	out->texcoord[0] = texcoord[0];
	out->texcoord[1] = texcoord[1];
}

static void VK_AliasEnsureNormalVertexCapacity(void)
{
	if (vk_alias_vertex_count + 1 > vk_alias_normal_capacity) {
		size_t new_capacity = max(vk_alias_normal_capacity * 2, 4096);

		vk_alias_normal_vertices = Q_realloc(vk_alias_normal_vertices,
			new_capacity * sizeof(vk_alias_normal_vertices[0]));
		vk_alias_normal_capacity = new_capacity;
	}
}

static void VK_AliasEmitVertexNormal(const float* position, const float* texcoord, const float* normal)
{
	vk_world_normal_vertex_t* out;

	VK_AliasEnsureNormalVertexCapacity();
	out = vk_alias_normal_vertices + vk_alias_vertex_count++;
	VectorCopy(position, out->position);
	out->texcoord[0] = texcoord[0];
	out->texcoord[1] = texcoord[1];
	if (normal) {
		VectorCopy(normal, out->normal);
	}
	else {
		VectorClear(out->normal);
	}
}

static vk_alias_draw_t* VK_AliasAllocDraw(void)
{
	vk_alias_draw_t* draw;

	if (vk_alias_draw_count + 1 > vk_alias_draw_capacity) {
		size_t new_capacity = max(vk_alias_draw_capacity * 2, 256);
		vk_alias_draws = Q_realloc(vk_alias_draws, new_capacity * sizeof(vk_alias_draws[0]));
		vk_alias_draw_capacity = new_capacity;
	}

	draw = &vk_alias_draws[vk_alias_draw_count++];
	return draw;
}

static void VK_AliasAddDraw(entity_t* ent, texture_ref texture, size_t first_vertex, const float* mvp, const vk_alias_outline_style_t* outline, const float* colour, float mode)
{
	vk_alias_draw_t* draw;

	if (vk_alias_vertex_count == first_vertex) {
		return;
	}

	draw = VK_AliasAllocDraw();
	draw->texture = texture;
	draw->first_vertex = (uint32_t)first_vertex;
	draw->vertex_count = (uint32_t)(vk_alias_vertex_count - first_vertex);
	memcpy(draw->mvp, mvp, sizeof(draw->mvp));
	memcpy(draw->colour, colour, sizeof(draw->colour));
	draw->mode = mode;
	draw->outline = (outline != NULL);
	draw->entity = ent;
	if (outline) {
		draw->outline_style = *outline;
	}
	else {
		memset(&draw->outline_style, 0, sizeof(draw->outline_style));
	}
}

/* Outline passes are traversed before the opaque alias pass, so an outline
 * draw is recorded as an empty request first and then attached to the vertex
 * range of the model's regular draw.  The shell is extruded in the vertex
 * shader, so the geometry is emitted and uploaded only once. */
static void VK_AliasAddOutlineRequest(entity_t* ent, texture_ref texture, const float* mvp, float scale, const vk_alias_outline_style_t* style)
{
	vk_alias_draw_t* draw = VK_AliasAllocDraw();

	draw->texture = texture;
	draw->first_vertex = 0;
	draw->vertex_count = 0;
	memcpy(draw->mvp, mvp, sizeof(draw->mvp));
	draw->outline = true;
	draw->outline_scale = scale;
	draw->entity = ent;
	draw->outline_style = *style;
	draw->colour[0] = draw->colour[1] = draw->colour[2] = draw->colour[3] = 1.0f;
	draw->mode = vk_world_mode_texture;
}

static qbool VK_AliasHasOutlineRequest(const entity_t* ent)
{
	size_t i;

	for (i = 0; i < vk_alias_draw_count; ++i) {
		if (vk_alias_draws[i].outline && vk_alias_draws[i].entity == ent) {
			return true;
		}
	}

	return false;
}

static qbool VK_AliasAnyOutlineRequest(void)
{
	size_t i;

	for (i = 0; i < vk_alias_draw_count; ++i) {
		if (vk_alias_draws[i].outline) {
			return true;
		}
	}

	return false;
}

static void VK_AliasAttachOutline(const entity_t* ent, size_t first_vertex, size_t vertex_count)
{
	size_t i;

	for (i = 0; i < vk_alias_draw_count; ++i) {
		vk_alias_draw_t* draw = &vk_alias_draws[i];

		if (draw->outline && draw->entity == ent && draw->vertex_count == 0) {
			draw->first_vertex = (uint32_t)first_vertex;
			draw->vertex_count = (uint32_t)vertex_count;
			return;
		}
	}
}

/* ------------------------------------------------------------------ */
/* 3D sprites / particles                                              */
/*                                                                     */
/* The engine collects billboards (QMB particles, classic particles,   */
/* chat icons, coronas) into R_Sprite3D batches while rendering the    */
/* 3D scene.  Convert them to triangles here and replay them after the */
/* world/brush/alias draws in VK_Present().                            */

typedef enum {
	vk_particle_blend_alpha,
	vk_particle_blend_multiply,
	vk_particle_blend_additive
} vk_particle_blend_t;

typedef struct vk_particle_draw_s {
	texture_ref texture;
	uint32_t first_vertex;
	uint32_t vertex_count;
	int blend;
} vk_particle_draw_t;

static vk_particle_vertex_t* vk_particle_vertices;
static size_t vk_particle_vertex_count;
static size_t vk_particle_vertex_capacity;
static vk_particle_draw_t* vk_particle_draws;
static size_t vk_particle_draw_count;
static size_t vk_particle_draw_capacity;
static float vk_particle_mvp[16];

static void VK_ParticleEmitVertex(const r_sprite3d_vert_t* v)
{
	vk_particle_vertex_t* out;

	if (vk_particle_vertex_count + 1 > vk_particle_vertex_capacity) {
		size_t new_capacity = max(vk_particle_vertex_capacity * 2, 4096);
		vk_particle_vertices = Q_realloc(vk_particle_vertices, new_capacity * sizeof(vk_particle_vertices[0]));
		vk_particle_vertex_capacity = new_capacity;
	}

	out = vk_particle_vertices + vk_particle_vertex_count++;
	VectorCopy(v->position, out->position);
	out->texcoord[0] = v->tex[0];
	out->texcoord[1] = v->tex[1];
	out->colour[0] = v->color[0];
	out->colour[1] = v->color[1];
	out->colour[2] = v->color[2];
	out->colour[3] = v->color[3];
}

static void VK_ParticleAddDraw(texture_ref texture, int blend, size_t first_vertex)
{
	vk_particle_draw_t* draw;

	if (vk_particle_vertex_count == first_vertex) {
		return;
	}

	if (vk_particle_draw_count > 0) {
		draw = &vk_particle_draws[vk_particle_draw_count - 1];
		if (draw->texture.index == texture.index && draw->blend == blend &&
			draw->first_vertex + draw->vertex_count == first_vertex) {
			draw->vertex_count += (uint32_t)(vk_particle_vertex_count - first_vertex);
			return;
		}
	}

	if (vk_particle_draw_count + 1 > vk_particle_draw_capacity) {
		size_t new_capacity = max(vk_particle_draw_capacity * 2, 256);
		vk_particle_draws = Q_realloc(vk_particle_draws, new_capacity * sizeof(vk_particle_draws[0]));
		vk_particle_draw_capacity = new_capacity;
	}

	draw = &vk_particle_draws[vk_particle_draw_count++];
	draw->texture = texture;
	draw->first_vertex = (uint32_t)first_vertex;
	draw->vertex_count = (uint32_t)(vk_particle_vertex_count - first_vertex);
	draw->blend = blend;
}

static int VK_SpriteBlendMode(r_state_id state)
{
	if (state == r_state_particles_qmb_textured_blood) {
		return vk_particle_blend_multiply;
	}
	if (state == r_state_coronas) {
		return vk_particle_blend_additive;
	}

	return vk_particle_blend_alpha;
}

void VK_Draw3DSpritesInline(void)
{
	unsigned int i, j;
	int k;

	vk_particle_vertex_count = 0;
	vk_particle_draw_count = 0;

	if (!batchCount || !vertexCount) {
		R_Sprite3DClearBatches();
		return;
	}

	R_MultiplyMatrix(R_ModelviewMatrix(), R_ProjectionMatrix(), vk_particle_mvp);

	for (i = 0; i < batchCount; ++i) {
		gl_sprite3d_batch_t* batch = &batches[i];
		int blend;

		if (!batch->count) {
			continue;
		}
		blend = VK_SpriteBlendMode(batch->rendering_state);

		for (j = 0; j < batch->count; ++j) {
			texture_ref texture = R_TextureReferenceIsValid(batch->texture) ? batch->texture : batch->textures[j];
			const r_sprite3d_vert_t* v = &verts[batch->firstVertices[j]];
			int num_vertices = batch->numVertices[j];
			size_t first_vertex = vk_particle_vertex_count;

			if (num_vertices < 3) {
				continue;
			}
			if (!R_TextureReferenceIsValid(texture)) {
				texture = solidwhite_texture;
			}

			switch (batch->primitive_id) {
			case r_primitive_triangle_strip:
				for (k = 0; k + 2 < num_vertices; ++k) {
					if (k & 1) {
						VK_ParticleEmitVertex(&v[k + 1]);
						VK_ParticleEmitVertex(&v[k]);
						VK_ParticleEmitVertex(&v[k + 2]);
					}
					else {
						VK_ParticleEmitVertex(&v[k]);
						VK_ParticleEmitVertex(&v[k + 1]);
						VK_ParticleEmitVertex(&v[k + 2]);
					}
				}
				break;
			case r_primitive_triangle_fan:
				for (k = 1; k + 1 < num_vertices; ++k) {
					VK_ParticleEmitVertex(&v[0]);
					VK_ParticleEmitVertex(&v[k]);
					VK_ParticleEmitVertex(&v[k + 1]);
				}
				break;
			case r_primitive_triangles:
				for (k = 0; k + 2 < num_vertices; k += 3) {
					VK_ParticleEmitVertex(&v[k]);
					VK_ParticleEmitVertex(&v[k + 1]);
					VK_ParticleEmitVertex(&v[k + 2]);
				}
				break;
			default:
				break;
			}

			VK_ParticleAddDraw(texture, blend, first_vertex);
		}
	}

	/* The GL renderers clear the shared sprite batches after drawing them;
	 * do the same so vertices do not accumulate across frames. */
	R_Sprite3DClearBatches();
}

void VK_DrawClassicParticles(int particles_to_draw)
{
	extern texture_ref particletexture;
	extern int particletexture_array_index;
	extern r_sprite3d_vert_t glvertices[];
	r_sprite3d_vert_t* vert;

	if (particles_to_draw <= 0) {
		return;
	}

	R_Sprite3DInitialiseBatch(SPRITE3D_PARTICLES_CLASSIC, r_state_particles_classic, particletexture,
		particletexture_array_index, r_primitive_triangles);
	vert = R_Sprite3DAddEntry(SPRITE3D_PARTICLES_CLASSIC, 3 * particles_to_draw);
	if (vert) {
		memcpy(vert, glvertices, particles_to_draw * 3 * sizeof(glvertices[0]));
	}
}

static void VK_WorldAddDraw(texture_ref texture, size_t first_vertex, int surface_type)
{
	vk_world_draw_t* draw;

	if (vk_world_vertex_count == first_vertex) {
		return;
	}

	if (vk_world_draw_count > 0) {
		draw = &vk_world_draws[vk_world_draw_count - 1];
		if (draw->texture.index == texture.index &&
			draw->surface_type == surface_type &&
			draw->first_vertex + draw->vertex_count == first_vertex) {
			draw->vertex_count += (uint32_t)(vk_world_vertex_count - first_vertex);
			return;
		}
	}

	if (vk_world_draw_count + 1 > vk_world_draw_capacity) {
		size_t new_capacity = max(vk_world_draw_capacity * 2, 256);
		vk_world_draws = Q_realloc(vk_world_draws, new_capacity * sizeof(vk_world_draws[0]));
		vk_world_draw_capacity = new_capacity;
	}

	draw = &vk_world_draws[vk_world_draw_count++];
	draw->texture = texture;
	draw->first_vertex = (uint32_t)first_vertex;
	draw->vertex_count = (uint32_t)(vk_world_vertex_count - first_vertex);
	draw->surface_type = surface_type;
}

static inline void VK_WorldEmitTriangle(const float* v0, const float* v1, const float* v2)
{
	vk_world_vertex_t* out;

	if (vk_world_vertex_count + 3 > vk_world_vertex_capacity) {
		size_t new_capacity = max(vk_world_vertex_capacity * 2, 4096);
		vk_world_vertices = Q_realloc(vk_world_vertices, new_capacity * sizeof(vk_world_vertices[0]));
		vk_world_vertex_capacity = new_capacity;
	}
	out = vk_world_vertices + vk_world_vertex_count;

	VectorCopy(v0, out[0].position);
	VectorCopy(v1, out[1].position);
	VectorCopy(v2, out[2].position);

	out[0].texcoord[0] = v0[3]; out[0].texcoord[1] = v0[4];
	out[1].texcoord[0] = v1[3]; out[1].texcoord[1] = v1[4];
	out[2].texcoord[0] = v2[3]; out[2].texcoord[1] = v2[4];

	vk_world_vertex_count += 3;
}

static inline void VK_WorldEmitTriangleNormal(const float* v0, const float* v1, const float* v2, const float* normal)
{
	vk_world_normal_vertex_t* out;

	if (vk_world_vertex_count + 3 > vk_world_normal_vertex_capacity) {
		size_t new_capacity = max(vk_world_normal_vertex_capacity * 2, 4096);
		vk_world_normal_vertices = Q_realloc(vk_world_normal_vertices, new_capacity * sizeof(vk_world_normal_vertices[0]));
		vk_world_normal_vertex_capacity = new_capacity;
	}
	out = vk_world_normal_vertices + vk_world_vertex_count;

	VectorCopy(v0, out[0].position);
	VectorCopy(v1, out[1].position);
	VectorCopy(v2, out[2].position);
	VectorCopy(normal, out[0].normal);
	VectorCopy(normal, out[1].normal);
	VectorCopy(normal, out[2].normal);

	out[0].texcoord[0] = v0[3]; out[0].texcoord[1] = v0[4];
	out[1].texcoord[0] = v1[3]; out[1].texcoord[1] = v1[4];
	out[2].texcoord[0] = v2[3]; out[2].texcoord[1] = v2[4];

	vk_world_vertex_count += 3;
}

typedef void (*vk_triangle_emit_fn)(const float* v0, const float* v1, const float* v2);
typedef void (*vk_triangle_emit_normal_fn)(const float* v0, const float* v1, const float* v2, const float* normal);

/* World polygons are stored in triangle-strip order (see
 * R_BrushModelPolygonToTriangleStrip), so replay them as a strip rather than
 * fanning from vertex 0.  Fanning a strip reorder leaves triangular gaps. */
static void VK_EmitPolygonTriangles(glpoly_t* poly, vk_triangle_emit_fn emit)
{
	int k;

	for (k = 0; k + 2 < poly->numverts; ++k) {
		if (k & 1) {
			emit(poly->verts[k + 1], poly->verts[k], poly->verts[k + 2]);
		}
		else {
			emit(poly->verts[k], poly->verts[k + 1], poly->verts[k + 2]);
		}
	}
}

static void VK_EmitPolygonTrianglesNormal(glpoly_t* poly, vk_triangle_emit_normal_fn emit, const float* normal)
{
	int k;

	for (k = 0; k + 2 < poly->numverts; ++k) {
		if (k & 1) {
			emit(poly->verts[k + 1], poly->verts[k], poly->verts[k + 2], normal);
		}
		else {
			emit(poly->verts[k], poly->verts[k + 1], poly->verts[k + 2], normal);
		}
	}
}

static texture_ref VK_SurfaceTexture(msurface_t* surf)
{
	texture_t* tex = surf->texinfo ? R_TextureAnimation(NULL, surf->texinfo->texture) : NULL;

	if (!tex) {
		return null_texture_reference;
	}

	/* Sky textures are not loaded into tex->gl_texturenum; the engine builds
	 * a solid sky texture instead.  Use it so sky surfaces are not holes. */
	if ((surf->flags & SURF_DRAWSKY) && R_TextureReferenceIsValid(solidskytexture)) {
		return solidskytexture;
	}

	return tex->gl_texturenum;
}

void VK_DrawWorld(void)
{
	model_t* world = cl.worldmodel;
	int i;

	vk_world_vertex_count = 0;
	vk_world_draw_count = 0;
	vk_brush_vertex_count = 0;
	vk_brush_draw_count = 0;
	vk_alias_vertex_count = 0;
	vk_alias_draw_count = 0;
	vk_particle_vertex_count = 0;
	vk_particle_draw_count = 0;
	vk_world_normals_needed = VK_WorldOutlineEnabled();
	vk_alias_normals_needed = vk_world_normals_needed;

	if (!world || world->type != mod_brush) {
		return;
	}

	for (i = 0; i < world->nummodelsurfaces; ++i) {
		msurface_t* surf = world->surfaces + world->firstmodelsurface + i;
		texture_ref texture = VK_SurfaceTexture(surf);
		size_t first_vertex = vk_world_vertex_count;
		int surface_type = 0;
		glpoly_t* poly;

		if (vk_world_normals_needed) {
			if (surf->flags & SURF_DRAWSKY) {
				surface_type = TEXTURE_TURB_SKY;
			}
			else if (surf->flags & SURF_DRAWTURB) {
				surface_type = surf->texinfo ? (surf->texinfo->texture->turbType & EZQ_SURFACE_TYPE) : 0;
				if (!surface_type) {
					surface_type = TEXTURE_TURB_OTHER;
				}
			}
		}

		if (vk_world_normals_needed) {
			for (poly = surf->polys; poly; poly = poly->next) {
				VK_EmitPolygonTrianglesNormal(poly, VK_WorldEmitTriangleNormal, surf->plane->normal);
			}
		}
		else {
			for (poly = surf->polys; poly; poly = poly->next) {
				VK_EmitPolygonTriangles(poly, VK_WorldEmitTriangle);
			}
		}

		VK_WorldAddDraw(texture, first_vertex, surface_type);
	}

	/* R_MultiplyMatrix(lhs, rhs, target) computes target = rhs * lhs, so
	 * pass modelview first to get projection * modelview. */
	R_MultiplyMatrix(R_ModelviewMatrix(), R_ProjectionMatrix(), vk_world_mvp);
	if (vk_world_normals_needed) {
		vk_world_far_z = R_FarPlaneZ();
	}
}

void VK_DrawBrushModel(entity_t* ent, qbool polygonOffset, qbool caustics)
{
	model_t* model;
	msurface_t* surf;
	float mvp[16];
	int i;

	(void)polygonOffset; (void)caustics;

	if (!ent || !ent->model || ent->model->type != mod_brush || ent->model->nummodelsurfaces <= 0) {
		return;
	}
	model = ent->model;

	R_MultiplyMatrix(R_ModelviewMatrix(), R_ProjectionMatrix(), mvp);

	for (i = 0; i < model->nummodelsurfaces; ++i) {
		texture_ref texture;
		size_t first_vertex;
		glpoly_t* poly;

		surf = model->surfaces + model->firstmodelsurface + i;
		texture = VK_SurfaceTexture(surf);
		first_vertex = vk_brush_vertex_count;

		/* Draw the model's surfaces like the world path, but per entity. */
		if (vk_world_normals_needed) {
			for (poly = surf->polys; poly; poly = poly->next) {
				VK_EmitPolygonTrianglesNormal(poly, VK_BrushEmitTriangleNormal, surf->plane->normal);
			}
		}
		else {
			for (poly = surf->polys; poly; poly = poly->next) {
				VK_EmitPolygonTriangles(poly, VK_BrushEmitTriangle);
			}
		}

		if (vk_brush_vertex_count == first_vertex) {
			continue;
		}
		VK_BrushAddDraw(texture, first_vertex, mvp);
	}
}

static void VK_PrepareAliasModel(model_t* model, aliashdr_t* hdr)
{
	/* The classic renderer frees the temporary CPU pose buffer once the data
	 * has been copied into its VBO; Vulkan reads it directly every frame, so
	 * release any previous copy when the model is reloaded. */
	if (model->temp_vbo_buffer) {
		Q_free(model->temp_vbo_buffer);
		model->temp_vbo_buffer = NULL;
	}
	GL_PrepareAliasModel(model, hdr);
}

static void VK_AliasOutlineStyle(entity_t* ent, int render_effects, vk_alias_outline_style_t* style)
{
	extern cvar_t gl_outline_use_player_color, gl_outline_color_model, gl_outline_color_team, gl_outline_color_enemy;
	float model_colour[3];
	float team_colour[3];
	float enemy_colour[3];
	int i;

	for (i = 0; i < 3; ++i) {
		model_colour[i] = (float)gl_outline_color_model.color[i] / 255.0f;
		team_colour[i] = gl_outline_color_team.string[0] ? (float)gl_outline_color_team.color[i] / 255.0f : model_colour[i];
		enemy_colour[i] = gl_outline_color_enemy.string[0] ? (float)gl_outline_color_enemy.color[i] / 255.0f : model_colour[i];
	}

	memset(style, 0, sizeof(*style));

	if ((render_effects & RF_PLAYERMODEL) && gl_outline_use_player_color.integer) {
		style->colour[3] = 1.0f;
		if (ent->scoreboard) {
			int tc = 16 * bound(0, ent->scoreboard->topcolor, 13) + 8;
			int bc = 16 * bound(0, ent->scoreboard->bottomcolor, 13) + 8;

			for (i = 0; i < 3; ++i) {
				style->top_colour[i] = (float)host_basepal[tc * 3 + i] / 256.0f;
				style->bottom_colour[i] = (float)host_basepal[bc * 3 + i] / 256.0f;
			}
		}
		style->top_colour[3] = (render_effects & RF_VWEPMODEL) ? 1.0f : 0.0f;
	}
	else if (render_effects & RF_PLAYERMODEL) {
		const float* colour = (ent->scoreboard && ent->scoreboard->teammate) ? team_colour : enemy_colour;

		VectorCopy(colour, style->colour);
	}
	else {
		VectorCopy(model_colour, style->colour);
	}
}

static void VK_DrawAliasFrame(entity_t* ent, model_t* model, int pose1, int pose2, texture_ref texture, texture_ref fb_texture, qbool outline, int effects, int render_effects, float lerpfrac)
{
	aliashdr_t* paliashdr;
	vbo_model_vert_t* vbo;
	float mvp[16];
	float colour[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float mode = vk_world_mode_texture;
	size_t first_vertex;
	int i;
	int verts_per_pose;

	(void)fb_texture; (void)effects;

	if (!ent || !model || model->type != mod_alias) {
		return;
	}

	paliashdr = (aliashdr_t*)Mod_Extradata(model);
	vbo = (vbo_model_vert_t*)model->temp_vbo_buffer;
	if (!paliashdr || !vbo || paliashdr->vertsPerPose <= 0) {
		return;
	}

	pose1 = bound(0, pose1, paliashdr->numposes - 1);
	pose2 = bound(0, pose2, paliashdr->numposes - 1);
	lerpfrac = bound(0, lerpfrac, 1);

	verts_per_pose = paliashdr->vertsPerPose;
	first_vertex = vk_alias_vertex_count;

	R_MultiplyMatrix(R_ModelviewMatrix(), R_ProjectionMatrix(), mvp);

	if (outline) {
		vk_alias_outline_style_t style;
		float scale = RuleSets_ModelOutlineScale();

		VK_AliasOutlineStyle(ent, render_effects, &style);
		VK_AliasAddOutlineRequest(ent, texture, mvp, scale, &style);
		return;
	}

	if (ent->custom_model) {
		qbool invalidate_texture;

		R_AliasModelColor(ent, colour, &invalidate_texture);
		mode = invalidate_texture ? vk_world_mode_colour : vk_world_mode_tinted;
	}
	/* All outline requests are recorded before the opaque pass, so once the
	 * first opaque model is emitted the frame-wide layout is known.  When
	 * any model has an outline, keep the outline normal in the same
	 * interleaved stream as the regular alias vertices. */
	if (!vk_alias_normals_needed) {
		vk_alias_normals_needed = VK_AliasAnyOutlineRequest();
	}

	if (vk_alias_normals_needed) {
		qbool needs_normals = VK_AliasHasOutlineRequest(ent);

		for (i = 0; i < verts_per_pose; ++i) {
			vbo_model_vert_t* v1 = &vbo[pose1 * verts_per_pose + i];
			vbo_model_vert_t* v2 = &vbo[pose2 * verts_per_pose + i];
			vec3_t position, normal;

			VectorInterpolate(v1->position, lerpfrac, v2->position, position);
			if (needs_normals) {
				VectorInterpolate(v1->normal, lerpfrac, v2->normal, normal);
			}
			else {
				VectorClear(normal);
			}
			VK_AliasEmitVertexNormal(position, v1->texture_coords, normal);
		}
	}
	else {
		for (i = 0; i < verts_per_pose; ++i) {
			vbo_model_vert_t* v1 = &vbo[pose1 * verts_per_pose + i];
			vbo_model_vert_t* v2 = &vbo[pose2 * verts_per_pose + i];
			vec3_t position;

			VectorInterpolate(v1->position, lerpfrac, v2->position, position);
			VK_AliasEmitVertex(position, v1->texture_coords);
		}
	}

	VK_AliasAddDraw(ent, texture, first_vertex, mvp, NULL, colour, mode);
	VK_AliasAttachOutline(ent, first_vertex, vk_alias_vertex_count - first_vertex);
}

static qbool VK_WorldVertexBufferCreate(VkDeviceSize size)
{
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	uint32_t i;

	if (vk_options.worldVertexBuffer != VK_NULL_HANDLE) {
		if (vk_options.worldVertexMapped) {
			vkUnmapMemory(vk_options.logicalDevice, vk_options.worldVertexMemory);
			vk_options.worldVertexMapped = NULL;
		}
		vkDestroyBuffer(vk_options.logicalDevice, vk_options.worldVertexBuffer, NULL);
		vk_options.worldVertexBuffer = VK_NULL_HANDLE;
	}
	if (vk_options.worldVertexMemory != VK_NULL_HANDLE) {
		vkFreeMemory(vk_options.logicalDevice, vk_options.worldVertexMemory, NULL);
		vk_options.worldVertexMemory = VK_NULL_HANDLE;
	}

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &vk_options.worldVertexBuffer) != VK_SUCCESS) {
		return false;
	}

	vkGetBufferMemoryRequirements(vk_options.logicalDevice, vk_options.worldVertexBuffer, &memRequirements);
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
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &vk_options.worldVertexMemory) != VK_SUCCESS) {
		return false;
	}
	if (vkBindBufferMemory(vk_options.logicalDevice, vk_options.worldVertexBuffer, vk_options.worldVertexMemory, 0) != VK_SUCCESS) {
		return false;
	}
	if (vkMapMemory(vk_options.logicalDevice, vk_options.worldVertexMemory, 0, VK_WHOLE_SIZE, 0, &vk_options.worldVertexMapped) != VK_SUCCESS) {
		vk_options.worldVertexMapped = NULL;
		return false;
	}

	vk_options.worldVertexCapacity = size;
	return true;
}

static qbool VK_WorldVertexBufferEnsure(VkDeviceSize size)
{
	if (vk_options.worldVertexBuffer != VK_NULL_HANDLE && vk_options.worldVertexCapacity >= size) {
		return vk_options.worldVertexMapped != NULL;
	}

	return VK_WorldVertexBufferCreate(max(size, 1024 * 1024));
}

static qbool VK_AliasNormalVertexBufferCreate(VkDeviceSize size)
{
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	uint32_t i;

	if (vk_options.aliasNormalVertexBuffer != VK_NULL_HANDLE) {
		if (vk_options.aliasNormalVertexMapped) {
			vkUnmapMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexMemory);
			vk_options.aliasNormalVertexMapped = NULL;
		}
		vkDestroyBuffer(vk_options.logicalDevice, vk_options.aliasNormalVertexBuffer, NULL);
		vk_options.aliasNormalVertexBuffer = VK_NULL_HANDLE;
	}
	if (vk_options.aliasNormalVertexMemory != VK_NULL_HANDLE) {
		vkFreeMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexMemory, NULL);
		vk_options.aliasNormalVertexMemory = VK_NULL_HANDLE;
	}

	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &vk_options.aliasNormalVertexBuffer) != VK_SUCCESS) {
		return false;
	}

	vkGetBufferMemoryRequirements(vk_options.logicalDevice, vk_options.aliasNormalVertexBuffer, &memRequirements);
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
	if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &vk_options.aliasNormalVertexMemory) != VK_SUCCESS) {
		return false;
	}
	if (vkBindBufferMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexBuffer, vk_options.aliasNormalVertexMemory, 0) != VK_SUCCESS) {
		return false;
	}
	if (vkMapMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexMemory, 0, VK_WHOLE_SIZE, 0, &vk_options.aliasNormalVertexMapped) != VK_SUCCESS) {
		vk_options.aliasNormalVertexMapped = NULL;
		return false;
	}

	vk_options.aliasNormalVertexCapacity = size;
	return true;
}

static qbool VK_AliasNormalVertexBufferEnsure(VkDeviceSize size)
{
	if (vk_options.aliasNormalVertexBuffer != VK_NULL_HANDLE && vk_options.aliasNormalVertexCapacity >= size) {
		return vk_options.aliasNormalVertexMapped != NULL;
	}

	return VK_AliasNormalVertexBufferCreate(max(size, 1024 * 1024));
}

static qbool VK_UploadWorldGeometry(void)
{
	VkDeviceSize world_bytes;
	VkDeviceSize brush_bytes;
	VkDeviceSize alias_bytes;
	VkDeviceSize particle_bytes = vk_particle_vertex_count * sizeof(vk_particle_vertex_t);
	VkDeviceSize particle_offset;
	VkDeviceSize size;

	if (vk_world_normals_needed) {
		/* Single interleaved position + texcoord + normal stream for the
		 * capture pass and all entity draws. */
		world_bytes = vk_world_vertex_count * sizeof(vk_world_normal_vertex_t);
		brush_bytes = vk_brush_vertex_count * sizeof(vk_world_normal_vertex_t);
		alias_bytes = vk_alias_vertex_count * sizeof(vk_world_normal_vertex_t);
	}
	else {
		world_bytes = vk_world_vertex_count * sizeof(vk_world_vertex_t);
		brush_bytes = vk_brush_vertex_count * sizeof(vk_world_vertex_t);
		alias_bytes = (!vk_alias_normals_needed ? vk_alias_vertex_count : 0) * sizeof(vk_world_vertex_t);
	}
	particle_offset = world_bytes + brush_bytes + alias_bytes;
	size = particle_offset + particle_bytes;

	if (size == 0) {
		return false;
	}
	if (!VK_WorldVertexBufferEnsure(size)) {
		return false;
	}

	if (vk_world_normals_needed) {
		if (world_bytes) {
			memcpy(vk_options.worldVertexMapped, vk_world_normal_vertices, world_bytes);
		}
		if (brush_bytes) {
			memcpy((byte*)vk_options.worldVertexMapped + world_bytes, vk_brush_normal_vertices, brush_bytes);
		}
		if (alias_bytes) {
			memcpy((byte*)vk_options.worldVertexMapped + world_bytes + brush_bytes, vk_alias_normal_vertices, alias_bytes);
		}
	}
	else {
		if (world_bytes) {
			memcpy(vk_options.worldVertexMapped, vk_world_vertices, world_bytes);
		}
		if (brush_bytes) {
			memcpy((byte*)vk_options.worldVertexMapped + world_bytes, vk_brush_vertices, brush_bytes);
		}
		if (alias_bytes) {
			memcpy((byte*)vk_options.worldVertexMapped + world_bytes + brush_bytes, vk_alias_vertices, alias_bytes);
		}
	}
	if (particle_bytes) {
		memcpy((byte*)vk_options.worldVertexMapped + particle_offset, vk_particle_vertices, particle_bytes);
	}

	if (!vk_world_normals_needed && vk_alias_normals_needed && vk_alias_vertex_count) {
		VkDeviceSize alias_normal_bytes = vk_alias_vertex_count * sizeof(vk_world_normal_vertex_t);

		if (VK_AliasNormalVertexBufferEnsure(alias_normal_bytes)) {
			memcpy(vk_options.aliasNormalVertexMapped, vk_alias_normal_vertices, alias_normal_bytes);
		}
	}

	return true;
}

/* Push constants shared by the world/alias fragment shader. */
typedef struct vk_world_constants_s {
	float mvp[16];
	float colour[4];
	float params[4];       /* x = vk_world_mode_* */
} vk_world_constants_t;

static void VK_WorldConstantsDefault(vk_world_constants_t* constants, const float* mvp)
{
	memcpy(constants->mvp, mvp, sizeof(constants->mvp));
	constants->colour[0] = constants->colour[1] = constants->colour[2] = constants->colour[3] = 1.0f;
	constants->params[0] = (float)vk_world_mode_texture;
	constants->params[1] = constants->params[2] = constants->params[3] = 0.0f;
}

/* World geometry pass: colour + world normal/depth capture (gl_outline & 2). */
static void VK_RecordWorldGeometry(VkCommandBuffer cmd)
{
	VkDeviceSize offset = 0;
	size_t i;

	if (vk_options.worldNormalPipeline == VK_NULL_HANDLE || vk_options.worldVertexBuffer == VK_NULL_HANDLE || vk_world_draw_count == 0) {
		return;
	}

	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldNormalPipeline);
	vkCmdBindVertexBuffers(cmd, 0, 1, &vk_options.worldVertexBuffer, &offset);

	for (i = 0; i < vk_world_draw_count; ++i) {
		VkDescriptorSet descriptorSet = VK_TextureDescriptorSet(vk_world_draws[i].texture);
		struct {
			float mvp[16];
			float params[4];
		} constants;

		if (!descriptorSet) {
			continue;
		}

		memcpy(constants.mvp, vk_world_mvp, sizeof(constants.mvp));
		constants.params[0] = vk_world_far_z;
		constants.params[1] = (float)vk_world_draws[i].surface_type;
		constants.params[2] = 0.0f;
		constants.params[3] = 0.0f;

		vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			0, sizeof(constants), &constants);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldPipelineLayout,
			0, 1, &descriptorSet, 0, NULL);
		vkCmdDraw(cmd, vk_world_draws[i].vertex_count, 1, vk_world_draws[i].first_vertex, 0);
	}
}

static qbool VK_WorldOutlineEnabled(void)
{
	extern cvar_t gl_outline;

	return (gl_outline.integer & 2) && RuleSets_AllowEdgeOutline();
}

/* Screen-space edge outline over the captured world normals/depth. */
static void VK_RecordWorldOutline(VkCommandBuffer cmd)
{
	extern cvar_t gl_outline_color_world, gl_outline_world_depth_threshold, gl_outline_world_normal_threshold;
	struct {
		float colour[4];
		float params[4];
	} constants;

	if (!VK_WorldOutlineEnabled()) {
		return;
	}
	if (vk_options.worldOutlinePipeline == VK_NULL_HANDLE || vk_options.worldOutlineDescriptorSet == VK_NULL_HANDLE) {
		return;
	}

	constants.colour[0] = (float)gl_outline_color_world.color[0] / 255.0f;
	constants.colour[1] = (float)gl_outline_color_world.color[1] / 255.0f;
	constants.colour[2] = (float)gl_outline_color_world.color[2] / 255.0f;
	constants.colour[3] = 1.0f;
	constants.params[0] = 1.0f;
	constants.params[1] = bound(1.0f, (float)gl_outline_world_depth_threshold.value, 16.0f) *
		(32767.0f / 255.0f) / vk_world_far_z;
	constants.params[2] = bound(0.0f, (float)gl_outline_world_normal_threshold.value, 0.999f);
	constants.params[3] = vk_world_far_z;

	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldOutlinePipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldOutlinePipelineLayout,
		0, 1, &vk_options.worldOutlineDescriptorSet, 0, NULL);
	vkCmdPushConstants(cmd, vk_options.worldOutlinePipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
		0, sizeof(constants), &constants);
	vkCmdDraw(cmd, 3, 1, 0, 0);
}

/* Draw the alias list in two groups: opaque models first, outline shells
 * last.  The shell is pushed out along the vertex normals and sits behind
 * the model surface, so drawing it after the model lets early-Z reject the
 * shell interior and only shade the rim, the way the GL renderer does. */
static void VK_RecordAliasDraws(VkCommandBuffer cmd, qbool outlines, VkPipeline opaquePipeline, uint32_t vertex_base, VkPipeline* boundPipeline)
{
	size_t i;

	for (i = 0; i < vk_alias_draw_count; ++i) {
		vk_alias_draw_t* draw = &vk_alias_draws[i];
		uint32_t first_vertex = vertex_base + draw->first_vertex;

		if (draw->outline != outlines) {
			continue;
		}
		if (outlines && draw->vertex_count == 0) {
			continue;
		}

		if (outlines) {
			vk_alias_outline_constants_t constants;

			if (vk_options.outlinePipeline == VK_NULL_HANDLE) {
				continue;
			}
			if (*boundPipeline != vk_options.outlinePipeline) {
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.outlinePipeline);
				*boundPipeline = vk_options.outlinePipeline;
			}

			memcpy(constants.mvp, draw->mvp, sizeof(constants.mvp));
			memcpy(constants.colour, draw->outline_style.colour, sizeof(constants.colour));
			memcpy(constants.top_colour, draw->outline_style.top_colour, sizeof(constants.top_colour));
			memcpy(constants.bottom_colour, draw->outline_style.bottom_colour, sizeof(constants.bottom_colour));
			constants.bottom_colour[3] = draw->outline_scale;

			vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				0, sizeof(constants), &constants);
			vkCmdDraw(cmd, draw->vertex_count, 1, first_vertex, 0);
		}
		else {
			VkDescriptorSet descriptorSet = VK_TextureDescriptorSet(draw->texture);
			vk_world_constants_t constants;

			if (opaquePipeline == VK_NULL_HANDLE || !descriptorSet) {
				continue;
			}
			if (*boundPipeline != opaquePipeline) {
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, opaquePipeline);
				*boundPipeline = opaquePipeline;
			}
			VK_WorldConstantsDefault(&constants, draw->mvp);
			memcpy(constants.colour, draw->colour, sizeof(constants.colour));
			constants.params[0] = draw->mode;
			constants.params[1] = VK_FormatIsSRGB(vk_options.physicalDeviceSurfaceFormat.format) ? 1.0f : 0.0f;
			vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				0, sizeof(constants), &constants);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldPipelineLayout,
				0, 1, &descriptorSet, 0, NULL);
			vkCmdDraw(cmd, draw->vertex_count, 1, first_vertex, 0);
		}
	}
}

/* World, brush models, alias models and particles; when world_edge_outline
 * is active the world was drawn by the capture pass so only entities and
 * particles are recorded here.  Runs after the world outline so entities
 * cover the map edges, matching the GL pass order. */
static void VK_RecordWorldEntities(VkCommandBuffer cmd, qbool draw_world)
{
	VkDeviceSize offset = 0;
	VkDeviceSize world_bytes;
	VkDeviceSize brush_bytes;
	VkDeviceSize alias_bytes;
	VkDeviceSize particle_offset;
	VkPipeline entityPipeline;
	size_t i;

	if (vk_world_normals_needed) {
		world_bytes = vk_world_vertex_count * sizeof(vk_world_normal_vertex_t);
		brush_bytes = vk_brush_vertex_count * sizeof(vk_world_normal_vertex_t);
		alias_bytes = vk_alias_vertex_count * sizeof(vk_world_normal_vertex_t);
		entityPipeline = vk_options.worldAliasPipeline;
	}
	else {
		world_bytes = vk_world_vertex_count * sizeof(vk_world_vertex_t);
		brush_bytes = vk_brush_vertex_count * sizeof(vk_world_vertex_t);
		alias_bytes = (!vk_alias_normals_needed ? vk_alias_vertex_count : 0) * sizeof(vk_world_vertex_t);
		entityPipeline = vk_options.worldPipeline;
	}
	particle_offset = world_bytes + brush_bytes + alias_bytes;

	if (entityPipeline != VK_NULL_HANDLE && vk_options.worldVertexBuffer != VK_NULL_HANDLE) {
		VkPipeline boundPipeline = entityPipeline;
		vk_world_constants_t world_constants;

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, entityPipeline);
		vkCmdBindVertexBuffers(cmd, 0, 1, &vk_options.worldVertexBuffer, &offset);

		if (draw_world) {
			VK_WorldConstantsDefault(&world_constants, vk_world_mvp);
			for (i = 0; i < vk_world_draw_count; ++i) {
				VkDescriptorSet descriptorSet = VK_TextureDescriptorSet(vk_world_draws[i].texture);

				if (!descriptorSet) {
					continue;
				}
				vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
					VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
					0, sizeof(world_constants), &world_constants);
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldPipelineLayout,
					0, 1, &descriptorSet, 0, NULL);
				vkCmdDraw(cmd, vk_world_draws[i].vertex_count, 1, vk_world_draws[i].first_vertex, 0);
			}
		}

		for (i = 0; i < vk_brush_draw_count; ++i) {
			VkDescriptorSet descriptorSet = VK_TextureDescriptorSet(vk_brush_draws[i].texture);
			vk_world_constants_t constants;

			if (!descriptorSet) {
				continue;
			}
			VK_WorldConstantsDefault(&constants, vk_brush_draws[i].mvp);
			vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				0, sizeof(constants), &constants);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldPipelineLayout,
				0, 1, &descriptorSet, 0, NULL);
			vkCmdDraw(cmd, vk_brush_draws[i].vertex_count, 1,
				vk_world_vertex_count + vk_brush_draws[i].first_vertex, 0);
		}

		if (vk_world_normals_needed) {
			uint32_t alias_base = (uint32_t)(vk_world_vertex_count + vk_brush_vertex_count);

			VK_RecordAliasDraws(cmd, false, vk_options.worldAliasPipeline, alias_base, &boundPipeline);
			VK_RecordAliasDraws(cmd, true, vk_options.worldAliasPipeline, alias_base, &boundPipeline);
		}
		else if (vk_alias_normals_needed) {
			if (vk_options.worldAliasPipeline != VK_NULL_HANDLE && vk_options.aliasNormalVertexBuffer != VK_NULL_HANDLE) {
				VkDeviceSize aliasOffset = 0;

				vkCmdBindVertexBuffers(cmd, 0, 1, &vk_options.aliasNormalVertexBuffer, &aliasOffset);
				VK_RecordAliasDraws(cmd, false, vk_options.worldAliasPipeline, 0, &boundPipeline);
				VK_RecordAliasDraws(cmd, true, vk_options.worldAliasPipeline, 0, &boundPipeline);
			}
		}
		else {
			VK_RecordAliasDraws(cmd, false, vk_options.worldPipeline,
				(uint32_t)(vk_world_vertex_count + vk_brush_vertex_count), &boundPipeline);
		}
	}

	if (vk_particle_vertex_count && vk_particle_draw_count) {
		VkPipeline boundPipeline = VK_NULL_HANDLE;
		vk_world_constants_t constants;

		VK_WorldConstantsDefault(&constants, vk_particle_mvp);
		vkCmdBindVertexBuffers(cmd, 0, 1, &vk_options.worldVertexBuffer, &particle_offset);

		for (i = 0; i < vk_particle_draw_count; ++i) {
			VkPipeline pipeline;
			VkDescriptorSet descriptorSet;

			switch (vk_particle_draws[i].blend) {
			case vk_particle_blend_multiply:
				pipeline = vk_options.particleMultiplyPipeline;
				break;
			case vk_particle_blend_additive:
				pipeline = vk_options.particleAdditivePipeline;
				break;
			default:
				pipeline = vk_options.particlePipeline;
				break;
			}

			descriptorSet = VK_TextureDescriptorSet(vk_particle_draws[i].texture);
			if (pipeline == VK_NULL_HANDLE || !descriptorSet) {
				continue;
			}
			if (pipeline != boundPipeline) {
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
				boundPipeline = pipeline;
			}

			vkCmdPushConstants(cmd, vk_options.worldPipelineLayout,
				VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
				0, sizeof(constants), &constants);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.worldPipelineLayout,
				0, 1, &descriptorSet, 0, NULL);
			vkCmdDraw(cmd, vk_particle_draws[i].vertex_count, 1,
				vk_particle_draws[i].first_vertex, 0);
		}
	}
}

/* ------------------------------------------------------------------ */
/* Debug frame capture: set EZQ_VK_CAPTURE=/path/file.ppm to write the  */
/* first frame that contains world geometry.  Used for automated        */
/* verification of the Vulkan output on headless/remote setups.         */

static struct {
	qbool enabled;
	qbool recorded;
	qbool captured;
	const char* path;
	VkBuffer buffer;
	VkDeviceMemory memory;
	uint32_t width;
	uint32_t height;
	uint32_t delay;
	uint32_t frame;
} vk_capture;

static void VK_CaptureRecord(VkCommandBuffer cmd, uint32_t imageIndex)
{
	VkBufferCreateInfo bufferInfo = { 0 };
	VkMemoryRequirements memRequirements;
	VkPhysicalDeviceMemoryProperties memoryProperties;
	VkMemoryAllocateInfo memAllocInfo = { 0 };
	VkImageMemoryBarrier barrier = { 0 };
	VkBufferImageCopy region = { 0 };
	uint32_t i;

	if (!vk_capture.enabled) {
		const char* path = getenv("EZQ_VK_CAPTURE");
		const char* wantmap = getenv("EZQ_VK_CAPTURE_MAP");

		if (!path || !*path || vk_world_vertex_count == 0) {
			return;
		}
		if (wantmap && *wantmap && (!cl.worldmodel || !strstr(cl.worldmodel->name, wantmap))) {
			return;
		}
		vk_capture.enabled = true;
		vk_capture.path = path;
		vk_capture.width = vk_options.swapChain.imageSize.width;
		vk_capture.height = vk_options.swapChain.imageSize.height;
		{
			const char* delay = getenv("EZQ_VK_CAPTURE_DELAY");

			vk_capture.delay = (delay && *delay) ? (uint32_t)Q_atoi(delay) : 0;
		}

		bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferInfo.size = (VkDeviceSize)vk_capture.width * vk_capture.height * 4;
		bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		if (vkCreateBuffer(vk_options.logicalDevice, &bufferInfo, NULL, &vk_capture.buffer) != VK_SUCCESS) {
			vk_capture.enabled = false;
			return;
		}
		vkGetBufferMemoryRequirements(vk_options.logicalDevice, vk_capture.buffer, &memRequirements);
		vkGetPhysicalDeviceMemoryProperties(vk_options.physicalDevice, &memoryProperties);
		for (i = 0; i < memoryProperties.memoryTypeCount; ++i) {
			if ((memRequirements.memoryTypeBits & (1u << i)) &&
				(memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
				break;
			}
		}
		if (i == memoryProperties.memoryTypeCount) {
			i = 0;
		}
		memAllocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		memAllocInfo.allocationSize = memRequirements.size;
		memAllocInfo.memoryTypeIndex = i;
		if (vkAllocateMemory(vk_options.logicalDevice, &memAllocInfo, NULL, &vk_capture.memory) != VK_SUCCESS) {
			vkDestroyBuffer(vk_options.logicalDevice, vk_capture.buffer, NULL);
			vk_capture.enabled = false;
			return;
		}
		vkBindBufferMemory(vk_options.logicalDevice, vk_capture.buffer, vk_capture.memory, 0);
	}
	if (vk_capture.recorded) {
		return;
	}
	if (vk_capture.frame++ < vk_capture.delay) {
		return;
	}

	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = vk_options.swapChain.images[imageIndex];
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
		0, NULL, 0, NULL, 1, &barrier);

	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1;
	region.imageExtent.width = vk_capture.width;
	region.imageExtent.height = vk_capture.height;
	region.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(cmd, vk_options.swapChain.images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk_capture.buffer, 1, &region);

	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = 0;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
		0, NULL, 0, NULL, 1, &barrier);

	vk_capture.recorded = true;
}

static void VK_CaptureFinish(void)
{
	VkFormat format = vk_options.physicalDeviceSurfaceFormat.format;
	uint8_t* pixels;
	FILE* file;
	size_t count = (size_t)vk_capture.width * vk_capture.height;
	size_t i;
	qbool bgr = (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB);

	if (!vk_capture.recorded || vk_capture.captured) {
		return;
	}
	vk_capture.captured = true;

	vkDeviceWaitIdle(vk_options.logicalDevice);
	if (vkMapMemory(vk_options.logicalDevice, vk_capture.memory, 0, VK_WHOLE_SIZE, 0, (void**)&pixels) != VK_SUCCESS) {
		return;
	}

	file = fopen(vk_capture.path, "wb");
	if (file) {
		fprintf(file, "P6\n%u %u\n255\n", vk_capture.width, vk_capture.height);
		for (i = 0; i < count; ++i) {
			const uint8_t* p = pixels + i * 4;
			uint8_t rgb[3];

			rgb[0] = bgr ? p[2] : p[0];
			rgb[1] = p[1];
			rgb[2] = bgr ? p[0] : p[2];
			fwrite(rgb, 1, sizeof(rgb), file);
		}
		fclose(file);
	}
	vkUnmapMemory(vk_options.logicalDevice, vk_capture.memory);
}

/* 'source' is the GLC float[VERTEXSIZE] */
int VK_BrushModelCopyVertToBuffer(model_t* mod, void* vbo_buffer_, int position, float* source, int lightmap, int material, float scaleS, float scaleT, msurface_t* surf, qbool has_fb_texture, qbool has_luma_texture)
{
	glc_vbo_world_vert_t* target = (glc_vbo_world_vert_t*)vbo_buffer_ + position;

	(void)mod; (void)material; (void)has_fb_texture; (void)has_luma_texture;

	VectorCopy(source, target->position);
	target->position[3] = 0.0f;
	target->material_coords[0] = source[3] * (scaleS ? scaleS : 1);
	target->material_coords[1] = source[4] * (scaleT ? scaleT : 1);
	target->detail_coords[0] = source[7];
	target->detail_coords[1] = source[8];
	target->lightmap_coords[0] = source[5];
	target->lightmap_coords[1] = source[6];
	target->lightmap_coords[2] = (float)lightmap;
	target->lightmap_coords[3] = 0.0f;
	target->flatstyle = 0.0f;

	return position + 1;
}

/* ------------------------------------------------------------------ */

qbool VK_CreateCommandBuffers(void)
{
	VkCommandPoolCreateInfo poolInfo = { 0 };
	VkCommandBufferAllocateInfo allocInfo = { 0 };
	VkSemaphoreCreateInfo semInfo = { 0 };

	if (vk_options.commandPool != VK_NULL_HANDLE) {
		vkDestroyCommandPool(vk_options.logicalDevice, vk_options.commandPool, NULL);
		vk_options.commandPool = VK_NULL_HANDLE;
	}
	Q_free(vk_options.commandBuffers);
	vk_options.commandBuffers = NULL;

	poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	poolInfo.queueFamilyIndex = VK_PhysicalDeviceGraphicsQueueFamilyIndex();
	poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	if (vkCreateCommandPool(vk_options.logicalDevice, &poolInfo, NULL, &vk_options.commandPool) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create command pool\n");
		return false;
	}

	vk_options.commandBuffers = Q_malloc(vk_options.swapChain.imageCount * sizeof(vk_options.commandBuffers[0]));
	allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocInfo.commandPool = vk_options.commandPool;
	allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocInfo.commandBufferCount = vk_options.swapChain.imageCount;
	if (vkAllocateCommandBuffers(vk_options.logicalDevice, &allocInfo, vk_options.commandBuffers) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to allocate command buffers\n");
		return false;
	}

	semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	if (vkCreateSemaphore(vk_options.logicalDevice, &semInfo, NULL, &vk_options.hudAcquireSemaphore) != VK_SUCCESS) {
		Con_Printf("vulkan: failed to create acquire semaphore\n");
		return false;
	}

	return true;
}

/* Formats whose attachment writes encode linear values as sRGB. */
static qbool VK_FormatIsSRGB(VkFormat format)
{
	return format == VK_FORMAT_B8G8R8A8_SRGB ||
		format == VK_FORMAT_R8G8B8A8_SRGB ||
		format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

/* Effective post-process gamma/contrast, matching GLM_PreRenderView and
 * GLM/GLC_RenderFramebuffers.  Without vid_software_palette the GL renderer
 * leaves gamma alone and applies contrast by drawing over the screen. */
static void VK_PostProcessParameters(float* gamma, float* contrast)
{
	float g = bound(0.3f, v_gamma.value, 3.0f);
	float c = bound(1.0f, v_contrast.value, 3.0f);

	if (R_OldGammaBehaviour()) {
		// The palette and textures already have vid_gamma baked in.
		g /= vid_gamma;
		c = (float)pow(c, vid_gamma);
	}
	if (!vid_software_palette.integer) {
		g = 1.0f;
	}

	*gamma = g;
	*contrast = c;
}

static qbool VK_PostProcessComputeReady(void)
{
	return vk_options.postProcessComputeAvailable &&
		vk_options.postProcessComputePipeline != VK_NULL_HANDLE &&
		vk_options.postProcessComputePipelineLayout != VK_NULL_HANDLE &&
		vk_options.postProcessComputeDescriptorSets != NULL &&
		vk_options.swapChain.storageUsage &&
		!VK_FormatIsSRGB(vk_options.physicalDeviceSurfaceFormat.format);
}

static qbool VK_PostProcessEnabled(void)
{
	float gamma, contrast;
	qbool graphicsReady = vk_options.postProcessAvailable && vk_options.postProcessPipeline != VK_NULL_HANDLE &&
		vk_options.postProcessTargets != NULL && vk_options.postProcessDescriptorSets != NULL &&
		vk_options.postProcessTargetCount == (uint32_t)vk_options.swapChain.imageCount &&
		vk_options.postProcessPresentFramebuffers != NULL;

	if (!graphicsReady && !VK_PostProcessComputeReady()) {
		return false;
	}

	VK_PostProcessParameters(&gamma, &contrast);
	return fabsf(gamma - 1.0f) > 0.0001f || fabsf(contrast - 1.0f) > 0.0001f;
}

/* GL clear colours are display-space values.  An sRGB attachment encodes
 * Vulkan clear colour values on write (they are treated as linear), so decode
 * them first to keep the stored bytes identical to GL. */
static float VK_DisplayToLinear(float value)
{
	value = bound(0.0f, value, 1.0f);
	return value <= 0.04045f ? value / 12.92f : (float)pow((value + 0.055) / 1.055, 2.4);
}

/* Clear colour matching R_Clear: gl_clear uses the fog colour when fog is
 * rendered, otherwise gl_clearColor; contrast clears use gl_clearColor. */
static void VK_ClearColour(float* colour)
{
	if (gl_clear.integer) {
		if (r_refdef2.fog_render) {
			colour[0] = r_refdef2.fog_color[0];
			colour[1] = r_refdef2.fog_color[1];
			colour[2] = r_refdef2.fog_color[2];
		}
		else {
			colour[0] = clearColor[0];
			colour[1] = clearColor[1];
			colour[2] = clearColor[2];
		}
	}
	else if (v_contrast.value > 1.0f) {
		colour[0] = clearColor[0];
		colour[1] = clearColor[1];
		colour[2] = clearColor[2];
	}
	else {
		colour[0] = 0.0f;
		colour[1] = 0.0f;
		colour[2] = 0.0f;
	}
	colour[3] = 1.0f;

	if (VK_FormatIsSRGB(vk_options.physicalDeviceSurfaceFormat.format)) {
		colour[0] = VK_DisplayToLinear(colour[0]);
		colour[1] = VK_DisplayToLinear(colour[1]);
		colour[2] = VK_DisplayToLinear(colour[2]);
	}
}

static void VK_RecordHud(VkCommandBuffer cmd)
{
	uint32_t i;

	if (vk_hud_draw_count > 0 && vk_options.hudVertexBuffer != VK_NULL_HANDLE) {
		VkDeviceSize vertexOffset = 0;

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.hudImagePipeline);
		vkCmdBindVertexBuffers(cmd, 0, 1, &vk_options.hudVertexBuffer, &vertexOffset);

		for (i = 0; i < vk_hud_draw_count; ++i) {
			VkDescriptorSet descriptorSet = VK_TextureDescriptorSet(vk_hud_draws[i].texture);

			if (!descriptorSet) {
				descriptorSet = VK_TextureDescriptorSet(null_texture_reference);
			}
			if (!descriptorSet) {
				continue;
			}

			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.hudImagePipelineLayout, 0, 1, &descriptorSet, 0, NULL);
			vkCmdDraw(cmd, vk_hud_draws[i].vertex_count, 1, vk_hud_draws[i].base_vertex, 0);
		}
	}
}

qbool VK_CreateFramebuffers(void)
{
	uint32_t i;
	VkFramebufferCreateInfo fbInfo = { 0 };
	VkImageView attachments[3];

	if (vk_options.swapChain.imageCount == 0 || !VK_RenderPassGet(vk_renderpass_none) ||
		!VK_RenderPassGet(vk_renderpass_world_normals)) {
		return false;
	}
	if (vk_options.depthImageView == VK_NULL_HANDLE || vk_options.worldNormalsImageView == VK_NULL_HANDLE) {
		return false;
	}

	Q_free(vk_options.swapChain.framebuffers);
	vk_options.swapChain.framebuffers = Q_malloc(vk_options.swapChain.imageCount * sizeof(vk_options.swapChain.framebuffers[0]));
	memset(vk_options.swapChain.framebuffers, 0,
		vk_options.swapChain.imageCount * sizeof(vk_options.swapChain.framebuffers[0]));

	fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_none);
	fbInfo.attachmentCount = 2;
	fbInfo.pAttachments = attachments;
	fbInfo.width = vk_options.swapChain.imageSize.width;
	fbInfo.height = vk_options.swapChain.imageSize.height;
	fbInfo.layers = 1;

	for (i = 0; i < vk_options.swapChain.imageCount; ++i) {
		attachments[0] = vk_options.swapChain.imageViews[i];
		attachments[1] = vk_options.depthImageView;
		if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &vk_options.swapChain.framebuffers[i]) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to create framebuffer %u\n", i);
			return false;
		}
	}

	/* World geometry pass: scene colour + depth + the normal/depth capture. */
	Q_free(vk_options.worldFramebuffers);
	vk_options.worldFramebuffers = Q_malloc(vk_options.swapChain.imageCount * sizeof(vk_options.worldFramebuffers[0]));
	memset(vk_options.worldFramebuffers, 0,
		vk_options.swapChain.imageCount * sizeof(vk_options.worldFramebuffers[0]));

	fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_world_normals);
	fbInfo.attachmentCount = 3;

	for (i = 0; i < vk_options.swapChain.imageCount; ++i) {
		attachments[0] = vk_options.swapChain.imageViews[i];
		attachments[1] = vk_options.depthImageView;
		attachments[2] = vk_options.worldNormalsImageView;
		if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &vk_options.worldFramebuffers[i]) != VK_SUCCESS) {
			Con_Printf("vulkan: failed to create world framebuffer %u\n", i);
			return false;
		}
	}

	/* Offscreen scene targets and post-process output targets.  These are
	 * only used while gl_gamma/gl_contrast are non-default. */
	if (vk_options.postProcessAvailable) {
		if (!VK_RenderPassGet(vk_renderpass_offscreen_none) ||
			!VK_RenderPassGet(vk_renderpass_offscreen_main_clear) ||
			!VK_RenderPassGet(vk_renderpass_offscreen_world_normals) ||
			!VK_RenderPassGet(vk_renderpass_present)) {
			return false;
		}

		if (vk_options.postProcessTargets == NULL ||
			vk_options.postProcessTargetCount != (uint32_t)vk_options.swapChain.imageCount) {
			return false;
		}

		for (i = 0; i < vk_options.swapChain.imageCount; ++i) {
			vk_post_process_target_t* target = &vk_options.postProcessTargets[i];

			/* Scene without outlines: one pass clears colour/depth and draws
			 * world, entities and HUD into the offscreen colour image. */
			fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_main_clear);
			fbInfo.attachmentCount = 2;
			attachments[0] = target->imageView;
			attachments[1] = vk_options.depthImageView;
			if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &target->clearFramebuffer) != VK_SUCCESS) {
				Con_Printf("vulkan: failed to create post-process clear framebuffer\n");
				return false;
			}

			/* Scene with outlines: the second pass loads the offscreen colour
			 * written by the world-normal capture pass. */
			fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_none);
			attachments[0] = target->imageView;
			attachments[1] = vk_options.depthImageView;
			if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &target->sceneFramebuffer) != VK_SUCCESS) {
				Con_Printf("vulkan: failed to create post-process scene framebuffer\n");
				return false;
			}

			/* World-normal capture pass: offscreen colour + depth + normals. */
			fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_world_normals);
			fbInfo.attachmentCount = 3;
			attachments[0] = target->imageView;
			attachments[1] = vk_options.depthImageView;
			attachments[2] = vk_options.worldNormalsImageView;
			if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &target->worldFramebuffer) != VK_SUCCESS) {
				Con_Printf("vulkan: failed to create post-process world framebuffer\n");
				return false;
			}
		}

		/* Post-process output: one framebuffer per swapchain image. */
		Q_free(vk_options.postProcessPresentFramebuffers);
		vk_options.postProcessPresentFramebuffers = Q_malloc(vk_options.swapChain.imageCount * sizeof(vk_options.postProcessPresentFramebuffers[0]));
		memset(vk_options.postProcessPresentFramebuffers, 0,
			vk_options.swapChain.imageCount * sizeof(vk_options.postProcessPresentFramebuffers[0]));

		fbInfo.renderPass = VK_RenderPassGet(vk_renderpass_present);
		fbInfo.attachmentCount = 1;
		for (i = 0; i < vk_options.swapChain.imageCount; ++i) {
			attachments[0] = vk_options.swapChain.imageViews[i];
			if (vkCreateFramebuffer(vk_options.logicalDevice, &fbInfo, NULL, &vk_options.postProcessPresentFramebuffers[i]) != VK_SUCCESS) {
				Con_Printf("vulkan: failed to create post-process present framebuffer %u\n", i);
				return false;
			}
		}
	}

	return true;
}

void VK_Present(void)
{

	uint32_t imageIndex = 0;
	VkRenderPassBeginInfo renderPassInfo = { 0 };
	VkClearValue clearValues[3] = { 0 };
	VkSubmitInfo submitInfo = { 0 };
	VkPresentInfoKHR presentInfo = { 0 };
	VkPipelineStageFlags waitDstStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	VkResult result;
	VkCommandBuffer cmd;

	if (vk_options.swapChain.handle == VK_NULL_HANDLE || !vk_options.commandBuffers || vk_options.swapChain.imageCount == 0) {
		return;
	}

	result = vkAcquireNextImageKHR(vk_options.logicalDevice, vk_options.swapChain.handle, UINT64_MAX, vk_options.hudAcquireSemaphore, VK_NULL_HANDLE, &imageIndex);
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		/* WIP: swapchain recreation not implemented yet */
		return;
	}
	/* SUBOPTIMAL means the image is still usable; keep presenting. */
	if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
		return;
	}

	cmd = vk_options.commandBuffers[imageIndex];
	vk_current_cmd = cmd;
	vkResetCommandBuffer(cmd, 0);

	{
		VkCommandBufferBeginInfo beginInfo = { 0 };
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		vkBeginCommandBuffer(cmd, &beginInfo);
	}

	VK_UploadWorldGeometry();

	VK_ClearColour(clearValues[0].color.float32);
	clearValues[1].depthStencil.depth = 1.0f;
	clearValues[1].depthStencil.stencil = 0;
	clearValues[2].color.float32[0] = 0.0f;
	clearValues[2].color.float32[1] = 0.0f;
	clearValues[2].color.float32[2] = 0.0f;
	clearValues[2].color.float32[3] = 0.0f;

	{
		qbool postProcess = VK_PostProcessEnabled();
		qbool computePostProcess = postProcess && VK_PostProcessComputeReady();

		renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		renderPassInfo.renderArea.offset.x = 0;
		renderPassInfo.renderArea.offset.y = 0;
		renderPassInfo.renderArea.extent = vk_options.swapChain.imageSize;

		if (postProcess && !computePostProcess) {
			vk_post_process_target_t* target = &vk_options.postProcessTargets[imageIndex];
			VkImageMemoryBarrier barrier = { 0 };

			/* Wait for the previous read of this offscreen target (from an
			 * earlier frame using the same swapchain image) before writing
			 * it again, then enter the attachment layout expected by the
			 * offscreen scene passes. */
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = target->image;
			barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.layerCount = 1;
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				0, 0, NULL, 0, NULL, 1, &barrier);

			if (VK_WorldOutlineEnabled()) {
				/* Offscreen pass A: world colour + normal/depth capture. */
				renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_world_normals);
				renderPassInfo.framebuffer = target->worldFramebuffer;
				renderPassInfo.clearValueCount = 3;
				renderPassInfo.pClearValues = clearValues;
				vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
				VK_RecordWorldGeometry(cmd);
				vkCmdEndRenderPass(cmd);

				/* Offscreen pass B: outline, models, particles and HUD. */
				renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_none);
				renderPassInfo.framebuffer = target->sceneFramebuffer;
				renderPassInfo.clearValueCount = 0;
				renderPassInfo.pClearValues = NULL;
				vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
				VK_RecordWorldOutline(cmd);
				VK_RecordWorldEntities(cmd, false);
			}
			else {
				/* Offscreen single scene pass: clear, world, models, particles. */
				renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_offscreen_main_clear);
				renderPassInfo.framebuffer = target->clearFramebuffer;
				renderPassInfo.clearValueCount = 2;
				renderPassInfo.pClearValues = clearValues;
				vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
				VK_RecordWorldEntities(cmd, true);
			}

			VK_RecordHud(cmd);
			vkCmdEndRenderPass(cmd);

			/* Post-process the whole scene (including HUD) into the
			 * swapchain image. */
			{
				float params[4] = { 0 };

				VK_PostProcessParameters(&params[0], &params[1]);
				params[2] = VK_FormatIsSRGB(vk_options.postProcessFormat) ? 1.0f : 0.0f;

				renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_present);
				renderPassInfo.framebuffer = vk_options.postProcessPresentFramebuffers[imageIndex];
				renderPassInfo.clearValueCount = 0;
				renderPassInfo.pClearValues = NULL;
				vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);

				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.postProcessPipeline);
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_options.postProcessPipelineLayout,
					0, 1, &vk_options.postProcessDescriptorSets[imageIndex], 0, NULL);
				vkCmdPushConstants(cmd, vk_options.postProcessPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
					0, sizeof(params), params);
				vkCmdDraw(cmd, 3, 1, 0, 0);

				vkCmdEndRenderPass(cmd);
			}
		}
		else if (VK_WorldOutlineEnabled()) {
			/* Pass A: world colour + world normal/depth capture.  The colour and
			 * depth attachment contents carry over into the main pass; the
			 * normals texture is consumed by the screen-space outline there. */
			renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_world_normals);
			renderPassInfo.framebuffer = vk_options.worldFramebuffers[imageIndex];
			renderPassInfo.clearValueCount = 3;
			renderPassInfo.pClearValues = clearValues;
			vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
			VK_RecordWorldGeometry(cmd);
			vkCmdEndRenderPass(cmd);

			/* Pass B: world outline, then brush/alias models, particles and the
			 * HUD. */
			renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_none);
			renderPassInfo.framebuffer = vk_options.swapChain.framebuffers[imageIndex];
			renderPassInfo.clearValueCount = 0;
			renderPassInfo.pClearValues = NULL;
			vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);

			VK_RecordWorldOutline(cmd);
			VK_RecordWorldEntities(cmd, false);

			VK_RecordHud(cmd);
			vkCmdEndRenderPass(cmd);
		}
		else {
			/* Single pass: clear colour/depth, draw the world without the MRT
			 * capture, then models, particles and the HUD. */
			renderPassInfo.renderPass = VK_RenderPassGet(vk_renderpass_main_clear);
			renderPassInfo.framebuffer = vk_options.swapChain.framebuffers[imageIndex];
			renderPassInfo.clearValueCount = 2;
			renderPassInfo.pClearValues = clearValues;
			vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);

			VK_RecordWorldEntities(cmd, true);

			VK_RecordHud(cmd);
			vkCmdEndRenderPass(cmd);
		}

		if (computePostProcess) {
			float params[4] = { 0 };
			VkImageMemoryBarrier barrier = { 0 };
			uint32_t groupsX = (vk_options.swapChain.imageSize.width + 255) / 256;
			uint32_t groupsY = (vk_options.swapChain.imageSize.height + 7) / 8;

			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = vk_options.swapChain.images[imageIndex];
			barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.layerCount = 1;
			barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);

			VK_PostProcessParameters(&params[0], &params[1]);

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk_options.postProcessComputePipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk_options.postProcessComputePipelineLayout,
				0, 1, &vk_options.postProcessComputeDescriptorSets[imageIndex], 0, NULL);
			vkCmdPushConstants(cmd, vk_options.postProcessComputePipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
				0, sizeof(params), params);
			vkCmdDispatch(cmd, groupsX, groupsY, 1);

			barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			barrier.dstAccessMask = 0;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
		}
	}

	VK_CaptureRecord(cmd, imageIndex);
	vkEndCommandBuffer(cmd);

	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &cmd;
	submitInfo.waitSemaphoreCount = 1;
	submitInfo.pWaitSemaphores = &vk_options.hudAcquireSemaphore;
	submitInfo.pWaitDstStageMask = &waitDstStage;
	vkQueueSubmit(vk_options.graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);

	presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	presentInfo.swapchainCount = 1;
	presentInfo.pSwapchains = &vk_options.swapChain.handle;
	presentInfo.pImageIndices = &imageIndex;
	vkQueuePresentKHR(vk_options.presentQueue, &presentInfo);

	VK_CaptureFinish();

	VK_HudResetFrame();
}

/* ------------------------------------------------------------------ */

qbool VK_Initialise(SDL_Window* window)
{
	memset(&vk_options, 0, sizeof(vk_options));

	if (!VK_CreateInstance(window, &vk_options.instance)) {
		return false;
	}

	if (!VK_CreateWindowSurface(window, vk_options.instance, &vk_options.surface)) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_SelectPhysicalDevice(vk_options.instance, vk_options.surface)) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateLogicalDevice(vk_options.instance)) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateSwapChain(window, vk_options.instance, vk_options.surface)) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateDepthResources()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateWorldNormalsResources()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreatePostProcessResources()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_RenderPassCreate(vk_renderpass_none) ||
		!VK_RenderPassCreate(vk_renderpass_offscreen_none) ||
		!VK_RenderPassCreate(vk_renderpass_main_clear) ||
		!VK_RenderPassCreate(vk_renderpass_offscreen_main_clear) ||
		!VK_RenderPassCreate(vk_renderpass_world_normals) ||
		!VK_RenderPassCreate(vk_renderpass_offscreen_world_normals) ||
		!VK_RenderPassCreate(vk_renderpass_present)) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateFramebuffers()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateGraphicsPipelines()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreatePostProcessPipeline()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreatePostProcessComputePipeline()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateWorldPipeline()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateWorldOutlinePipeline()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateParticlePipelines()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	if (!VK_CreateCommandBuffers()) {
		VK_Shutdown(r_shutdown_full);
		return false;
	}

	VK_InitialiseBufferHandling(&buffers);
	VK_InitialiseVAOHandling();

	VK_FillRendererAPI();

	VK_PopulateConfig();

	Con_Printf("Vulkan initialised successfully\n");
	return true;
}

void VK_Shutdown(r_shutdown_mode_t mode)
{
	if (mode != r_shutdown_reload) {
		VK_DestroyPostProcessPipeline();
		VK_DestroyPostProcessComputePipeline();
		VK_DestroySwapChain();

		if (vk_options.hudImagePipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.hudImagePipeline, NULL);
			vk_options.hudImagePipeline = VK_NULL_HANDLE;
		}
		if (vk_options.hudImagePipelineLayout) {
			vkDestroyPipelineLayout(vk_options.logicalDevice, vk_options.hudImagePipelineLayout, NULL);
			vk_options.hudImagePipelineLayout = VK_NULL_HANDLE;
		}
		if (vk_options.hudDescriptorSetLayout) {
			vkDestroyDescriptorSetLayout(vk_options.logicalDevice, vk_options.hudDescriptorSetLayout, NULL);
			vk_options.hudDescriptorSetLayout = VK_NULL_HANDLE;
		}
		if (vk_options.hudDescriptorPool) {
			vkDestroyDescriptorPool(vk_options.logicalDevice, vk_options.hudDescriptorPool, NULL);
			vk_options.hudDescriptorPool = VK_NULL_HANDLE;
		}
		if (vk_options.hudSampler) {
			vkDestroySampler(vk_options.logicalDevice, vk_options.hudSampler, NULL);
			vk_options.hudSampler = VK_NULL_HANDLE;
		}
		if (vk_options.worldPipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.worldPipeline, NULL);
			vk_options.worldPipeline = VK_NULL_HANDLE;
		}
		if (vk_options.worldAliasPipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.worldAliasPipeline, NULL);
			vk_options.worldAliasPipeline = VK_NULL_HANDLE;
		}
		if (vk_options.outlinePipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.outlinePipeline, NULL);
			vk_options.outlinePipeline = VK_NULL_HANDLE;
		}
		if (vk_options.worldNormalPipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.worldNormalPipeline, NULL);
			vk_options.worldNormalPipeline = VK_NULL_HANDLE;
		}
		if (vk_options.worldOutlinePipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.worldOutlinePipeline, NULL);
			vk_options.worldOutlinePipeline = VK_NULL_HANDLE;
		}
		if (vk_options.worldOutlinePipelineLayout) {
			vkDestroyPipelineLayout(vk_options.logicalDevice, vk_options.worldOutlinePipelineLayout, NULL);
			vk_options.worldOutlinePipelineLayout = VK_NULL_HANDLE;
		}
		if (vk_options.worldOutlineDescriptorPool) {
			vkDestroyDescriptorPool(vk_options.logicalDevice, vk_options.worldOutlineDescriptorPool, NULL);
			vk_options.worldOutlineDescriptorPool = VK_NULL_HANDLE;
		}
		if (vk_options.worldOutlineSetLayout) {
			vkDestroyDescriptorSetLayout(vk_options.logicalDevice, vk_options.worldOutlineSetLayout, NULL);
			vk_options.worldOutlineSetLayout = VK_NULL_HANDLE;
		}
		if (vk_options.particlePipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.particlePipeline, NULL);
			vk_options.particlePipeline = VK_NULL_HANDLE;
		}
		if (vk_options.particleMultiplyPipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.particleMultiplyPipeline, NULL);
			vk_options.particleMultiplyPipeline = VK_NULL_HANDLE;
		}
		if (vk_options.particleAdditivePipeline) {
			vkDestroyPipeline(vk_options.logicalDevice, vk_options.particleAdditivePipeline, NULL);
			vk_options.particleAdditivePipeline = VK_NULL_HANDLE;
		}
		if (vk_options.worldPipelineLayout) {
			vkDestroyPipelineLayout(vk_options.logicalDevice, vk_options.worldPipelineLayout, NULL);
			vk_options.worldPipelineLayout = VK_NULL_HANDLE;
		}
		if (vk_options.worldTextureDescriptorPool) {
			vkDestroyDescriptorPool(vk_options.logicalDevice, vk_options.worldTextureDescriptorPool, NULL);
			vk_options.worldTextureDescriptorPool = VK_NULL_HANDLE;
		}
		if (vk_options.worldTextureSetLayout) {
			vkDestroyDescriptorSetLayout(vk_options.logicalDevice, vk_options.worldTextureSetLayout, NULL);
			vk_options.worldTextureSetLayout = VK_NULL_HANDLE;
		}

		if (vk_options.hudVertexMapped && vk_options.hudVertexMemory) {
			vkUnmapMemory(vk_options.logicalDevice, vk_options.hudVertexMemory);
		}
		vk_options.hudVertexMapped = NULL;
		if (vk_options.hudVertexBuffer) {
			vkDestroyBuffer(vk_options.logicalDevice, vk_options.hudVertexBuffer, NULL);
			vk_options.hudVertexBuffer = VK_NULL_HANDLE;
		}
		if (vk_options.hudVertexMemory) {
			vkFreeMemory(vk_options.logicalDevice, vk_options.hudVertexMemory, NULL);
			vk_options.hudVertexMemory = VK_NULL_HANDLE;
		}

		if (vk_options.worldVertexMapped && vk_options.worldVertexMemory) {
			vkUnmapMemory(vk_options.logicalDevice, vk_options.worldVertexMemory);
		}
		vk_options.worldVertexMapped = NULL;
		if (vk_options.worldVertexBuffer) {
			vkDestroyBuffer(vk_options.logicalDevice, vk_options.worldVertexBuffer, NULL);
			vk_options.worldVertexBuffer = VK_NULL_HANDLE;
		}
		if (vk_options.worldVertexMemory) {
			vkFreeMemory(vk_options.logicalDevice, vk_options.worldVertexMemory, NULL);
			vk_options.worldVertexMemory = VK_NULL_HANDLE;
		}

		if (vk_options.aliasNormalVertexMapped && vk_options.aliasNormalVertexMemory) {
			vkUnmapMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexMemory);
		}
		vk_options.aliasNormalVertexMapped = NULL;
		if (vk_options.aliasNormalVertexBuffer) {
			vkDestroyBuffer(vk_options.logicalDevice, vk_options.aliasNormalVertexBuffer, NULL);
			vk_options.aliasNormalVertexBuffer = VK_NULL_HANDLE;
		}
		if (vk_options.aliasNormalVertexMemory) {
			vkFreeMemory(vk_options.logicalDevice, vk_options.aliasNormalVertexMemory, NULL);
			vk_options.aliasNormalVertexMemory = VK_NULL_HANDLE;
		}

		Q_free(vk_world_vertices);
		vk_world_vertices = NULL;
		vk_world_vertex_capacity = 0;
		vk_world_vertex_count = 0;
		Q_free(vk_world_normal_vertices);
		vk_world_normal_vertices = NULL;
		vk_world_normal_vertex_capacity = 0;
		vk_world_normals_needed = false;
		Q_free(vk_world_draws);
		vk_world_draws = NULL;
		vk_world_draw_capacity = 0;
		vk_world_draw_count = 0;

		Q_free(vk_brush_vertices);
		vk_brush_vertices = NULL;
		vk_brush_vertex_capacity = 0;
		vk_brush_vertex_count = 0;
		Q_free(vk_brush_normal_vertices);
		vk_brush_normal_vertices = NULL;
		vk_brush_normal_vertex_capacity = 0;
		Q_free(vk_brush_draws);
		vk_brush_draws = NULL;
		vk_brush_draw_capacity = 0;
		vk_brush_draw_count = 0;

		Q_free(vk_alias_vertices);
		vk_alias_vertices = NULL;
		vk_alias_vertex_capacity = 0;
		vk_alias_vertex_count = 0;
		Q_free(vk_alias_normal_vertices);
		vk_alias_normal_vertices = NULL;
		vk_alias_normal_capacity = 0;
		vk_alias_normals_needed = false;
		Q_free(vk_alias_draws);
		vk_alias_draws = NULL;
		vk_alias_draw_capacity = 0;
		vk_alias_draw_count = 0;

		Q_free(vk_particle_vertices);
		vk_particle_vertices = NULL;
		vk_particle_vertex_capacity = 0;
		vk_particle_vertex_count = 0;
		Q_free(vk_particle_draws);
		vk_particle_draws = NULL;
		vk_particle_draw_capacity = 0;
		vk_particle_draw_count = 0;

		/* The capture buffer belongs to the device being destroyed. */
		if (vk_capture.buffer) {
			vkDestroyBuffer(vk_options.logicalDevice, vk_capture.buffer, NULL);
			vk_capture.buffer = VK_NULL_HANDLE;
		}
		if (vk_capture.memory) {
			vkFreeMemory(vk_options.logicalDevice, vk_capture.memory, NULL);
			vk_capture.memory = VK_NULL_HANDLE;
		}
		memset(&vk_capture, 0, sizeof(vk_capture));

		if (vk_options.commandPool) {
			vkDestroyCommandPool(vk_options.logicalDevice, vk_options.commandPool, NULL);
			vk_options.commandPool = VK_NULL_HANDLE;
		}
		Q_free(vk_options.commandBuffers);
		if (vk_options.hudAcquireSemaphore) {
			vkDestroySemaphore(vk_options.logicalDevice, vk_options.hudAcquireSemaphore, NULL);
			vk_options.hudAcquireSemaphore = VK_NULL_HANDLE;
		}

		VK_RenderPassDelete();

		if (vk_options.instance) {
			VK_DestroyWindowSurface(vk_options.instance, vk_options.surface);
			VK_ShutdownDebugCallback(vk_options.instance);
			vkDestroyInstance(vk_options.instance, NULL);
		}

		memset(&vk_options, 0, sizeof(vk_options));
	}
}

void VK_PopulateConfig(void)
{
	static char version_string[64];
	const VkPhysicalDeviceProperties* properties = &vk_options.physicalDeviceProperties;

	/* The shared texture code uses these values to decide how far an image
	 * can be scaled down while it is uploaded.  They are normally filled in
	 * by the OpenGL context creation, which does not run for Vulkan. */
	if (vk_options.physicalDevice == VK_NULL_HANDLE) {
		return;
	}

	glConfig.gl_max_size_default = (int)properties->limits.maxImageDimension2D;
	glConfig.max_3d_texture_size = (int)properties->limits.maxImageDimension3D;
	glConfig.max_texture_depth = (int)properties->limits.maxImageArrayLayers;
	glConfig.texture_units = 16;
	glConfig.colorBits = 32;
	glConfig.depthBits = 24;
	glConfig.stencilBits = 8;
	glConfig.hardwareType = GLHW_GENERIC;

	glConfig.majorVersion = (int)VK_API_VERSION_MAJOR(properties->apiVersion);
	glConfig.minorVersion = (int)VK_API_VERSION_MINOR(properties->apiVersion);
	snprintf(version_string, sizeof(version_string), "Vulkan %u.%u.%u",
		VK_API_VERSION_MAJOR(properties->apiVersion),
		VK_API_VERSION_MINOR(properties->apiVersion),
		VK_API_VERSION_PATCH(properties->apiVersion));
	glConfig.version_string = (const unsigned char*)version_string;
	glConfig.renderer_string = (const unsigned char*)properties->deviceName;
	glConfig.vendor_string = (const unsigned char*)"Vulkan";
	glConfig.glsl_version = (const unsigned char*)"SPIR-V";
}

static const char* VK_DescriptiveString(void)
{
	const char* device = vk_options.physicalDeviceProperties.deviceName;
	return (device && device[0]) ? device : "Vulkan";
}

/* ------------------------------------------------------------------ */
/* WIP stubs for the 3D world / post-processing paths (2D image path is
 * implemented in vk_draw.c, textures in vk_texture.c). */

static void VK_Stub_CvarForceRecompile(cvar_t* cvar) { (void)cvar; }
static void VK_Stub_Viewport(int x, int y, int width, int height) { (void)x; (void)y; (void)width; (void)height; }
static void VK_Stub_InvalidateViewport(void) {}
static void VK_Stub_ApplyRenderingState(r_state_id state) { (void)state; }
static void VK_Stub_PrepareModelRendering(qbool vid_restart) { (void)vid_restart; }
static void VK_Stub_DrawSky(void) {}
static void VK_Stub_DrawAliasModelShadow(entity_t* ent) { (void)ent; }
static void VK_Stub_DrawAliasModelPowerupShell(entity_t* ent) { (void)ent; }
static void VK_Stub_DrawAlias3ModelPowerupShell(entity_t* ent) { (void)ent; }
static void VK_Stub_DrawSpriteModel(entity_t* ent) { (void)ent; }
static void VK_DrawSimpleItem(model_t* model, int skin, vec3_t origin, float scale, vec3_t up, vec3_t right, float alpha)
{
	texture_ref texture;
	r_sprite3d_vert_t* vert;

	(void)alpha;

	if (!model || skin < 0 || skin >= MAX_SIMPLE_TEXTURES) {
		return;
	}
	texture = model->simpletexture[skin];
	if (!R_TextureReferenceIsValid(texture)) {
		return;
	}

	/* Simple items are sprites: queue them with the other 3D sprites so
	 * they are replayed by the sprite pipeline (depth test, no depth
	 * write) after the aliases and the viewmodel, exactly like GL. */
	vert = R_Sprite3DAddEntrySpecific(SPRITE3D_ENTITIES, 4, texture);
	if (vert) {
		R_Sprite3DRender(vert, origin, up, right, scale, -scale, -scale, scale, 1, 1, 0, 1);
	}
}

static void VK_Stub_DrawDisc(void) {}
static void VK_Stub_SetupGL(void) {}
/* The engine only calls renderer.DrawBrushModel() when the model has at
 * least one chained texture (clmodel->last_texture_chained >= 0).  The
 * Vulkan path draws every surface directly from its polygon list, so it
 * does not need real texture chains, but it must still report the model as
 * drawable or all brush entities (doors, lifts, moving platforms) vanish. */
static void VK_ChainBrushModelSurfaces(model_t* model, entity_t* ent)
{
	int first = model->numtextures;
	int last = -1;
	int i;

	(void)ent;

	for (i = 0; i < model->nummodelsurfaces; ++i) {
		msurface_t* surf = model->surfaces + model->firstmodelsurface + i;

		if (!surf->polys || !surf->texinfo || surf->texinfo->miptex < 0) {
			continue;
		}
		first = min(first, surf->texinfo->miptex);
		last = max(last, surf->texinfo->miptex);
	}

	if (last >= 0) {
		model->first_texture_chained = first;
		model->last_texture_chained = last;
	}
}
static void VK_Stub_ClearRenderingSurface(qbool clear_color) { (void)clear_color; }
static void VK_Stub_DrawWaterSurfaces(void) {}
static void VK_Stub_ScreenDrawStart(void) {}
static void VK_EnsureFinished(void)
{
	if (vk_options.logicalDevice != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(vk_options.logicalDevice);
	}
}
static void VK_Stub_Begin2DRendering(void) {}
static qbool VK_Stub_IsFramebufferEnabled3D(void) { return false; }
static void VK_Stub_RenderView(void) {}
static void VK_Stub_PreRenderView(void) {}
static void VK_Stub_PostProcessScreen(void) {}
static void VK_Stub_BrightenScreen(void) {}
static void VK_Stub_PolyBlend(float v_blend[4]) { (void)v_blend; }
static void VK_Stub_TimeRefresh(void) {}
static void VK_Stub_Screenshot(byte* buffer, size_t size) { (void)buffer; (void)size; }
static size_t VK_Stub_ScreenshotWidth(void) { return 0; }
static size_t VK_Stub_ScreenshotHeight(void) { return 0; }
static void VK_Stub_TextureInitialiseState(void) {}
static void VK_Stub_TextureLabelSet(texture_ref texnum, const char* identifier) { (void)texnum; (void)identifier; }
static void VK_Stub_TextureCompressionSet(qbool enabled) { (void)enabled; }
static void VK_Stub_TextureSetAnisotropy(texture_ref texture, int anisotropy) { (void)texture; (void)anisotropy; }
static void VK_Stub_TextureLoadCubemapFace(texture_ref cubemap, r_cubemap_direction_id direction, const byte* data, int width, int height)
{ (void)cubemap; (void)direction; (void)data; (void)width; (void)height; }
static void VK_Stub_BindVertexArrayElementBuffer(r_vao_id vao, r_buffer_id ref) { (void)vao; (void)ref; }
static void VK_Stub_Prepare3DSprites(void) {}
static void VK_Stub_Draw3DSprites(void) {}
static qbool VK_Stub_SceneTrisSupported(void) { return false; }
static void VK_Stub_DrawSceneTrisInline(void) {}
static void VK_Stub_RenderFramebuffers(void) {}
static qbool VK_Stub_FramebufferCreate(framebuffer_id id, int width, int height) { (void)id; (void)width; (void)height; return true; }
static void VK_Stub_LightmapFrameInit(void)
{
}

static void VK_Stub_RenderDynamicLightmaps(msurface_t* surf, qbool world)
{
	(void)surf; (void)world;
}

static void VK_Stub_InvalidateLightmapTextures(void)
{
}

static void VK_Stub_LightmapShutdown(void)
{
}

static void VK_Stub_ProgramsInitialise(void) {}
static void VK_Stub_ProgramsShutdown(qbool restarting) { (void)restarting; }

/* ------------------------------------------------------------------ */

void VK_FillRendererAPI(void)
{
	// Meta
	renderer.Shutdown = VK_Shutdown;
	renderer.DescriptiveString = VK_DescriptiveString;
	renderer.PrintGfxInfo = VK_PrintGfxInfo;

	// Config/State
	renderer.Viewport = VK_Stub_Viewport;
	renderer.InvalidateViewport = VK_Stub_InvalidateViewport;
	renderer.ApplyRenderingState = VK_Stub_ApplyRenderingState;
	renderer.PrepareModelRendering = VK_Stub_PrepareModelRendering;
	renderer.PrepareAliasModel = VK_PrepareAliasModel;
	renderer.CvarForceRecompile = VK_Stub_CvarForceRecompile;

	// Sky surfaces
	renderer.DrawSky = VK_Stub_DrawSky;
	renderer.DrawWorld = VK_DrawWorld;

	// Entities
	renderer.DrawAliasFrame = VK_DrawAliasFrame;
	renderer.DrawAlias3Model = VK_DrawAlias3Model;
	renderer.DrawAliasModelShadow = VK_Stub_DrawAliasModelShadow;
	renderer.DrawAliasModelPowerupShell = VK_Stub_DrawAliasModelPowerupShell;
	renderer.DrawAlias3ModelPowerupShell = VK_Stub_DrawAlias3ModelPowerupShell;
	renderer.DrawSpriteModel = VK_Stub_DrawSpriteModel;
	renderer.DrawSimpleItem = VK_DrawSimpleItem;
	renderer.DrawBrushModel = VK_DrawBrushModel;
	renderer.BrushModelCopyVertToBuffer = VK_BrushModelCopyVertToBuffer;

	// Particles
	renderer.DrawClassicParticles = VK_DrawClassicParticles;

	// HUD
	renderer.DrawImage = VK_DrawImage;
	renderer.DrawRectangle = VK_DrawRectangle;
	renderer.AdjustImages = VK_AdjustImages;
	renderer.DrawDisc = VK_Stub_DrawDisc;

	// Lightmaps
	renderer.UploadLightmap = VK_UploadLightmap;
	renderer.LightmapFrameInit = VK_Stub_LightmapFrameInit;
	renderer.RenderDynamicLightmaps = VK_Stub_RenderDynamicLightmaps;
	renderer.CreateLightmapTextures = VK_CreateLightmapTextures;
	renderer.BuildLightmap = VK_BuildLightmap;
	renderer.InvalidateLightmapTextures = VK_Stub_InvalidateLightmapTextures;
	renderer.LightmapShutdown = VK_Stub_LightmapShutdown;

	// Rendering loop
	renderer.SetupGL = VK_Stub_SetupGL;
	renderer.ChainBrushModelSurfaces = VK_ChainBrushModelSurfaces;
	renderer.ClearRenderingSurface = VK_Stub_ClearRenderingSurface;
	renderer.DrawWaterSurfaces = VK_Stub_DrawWaterSurfaces;
	renderer.ScreenDrawStart = VK_Stub_ScreenDrawStart;
	renderer.EnsureFinished = VK_EnsureFinished;
	renderer.Begin2DRendering = VK_Stub_Begin2DRendering;
	renderer.IsFramebufferEnabled3D = VK_Stub_IsFramebufferEnabled3D;

	// Post-processing (scene)
	renderer.RenderView = VK_Stub_RenderView;
	renderer.PreRenderView = VK_Stub_PreRenderView;

	// Post-processing (screen)
	renderer.PostProcessScreen = VK_Stub_PostProcessScreen;
	renderer.BrightenScreen = VK_Stub_BrightenScreen;
	renderer.PolyBlend = VK_Stub_PolyBlend;

	// Performance
	renderer.TimeRefresh = VK_Stub_TimeRefresh;

	// Misc
	renderer.Screenshot = VK_Stub_Screenshot;
	renderer.ScreenshotWidth = VK_Stub_ScreenshotWidth;
	renderer.ScreenshotHeight = VK_Stub_ScreenshotHeight;

	// Textures
	renderer.TextureInitialiseState = VK_Stub_TextureInitialiseState;
	renderer.TextureDelete = VK_TextureDelete;
	renderer.TextureMipmapGenerate = VK_TextureMipmapGenerate;
	renderer.TextureWrapModeClamp = VK_TextureWrapModeClamp;
	renderer.TextureLabelSet = VK_Stub_TextureLabelSet;
	renderer.TextureUnitBind = VK_TextureUnitBind;
	renderer.TextureIsUnitBound = VK_TextureIsUnitBound;
	renderer.TextureUnitMultiBind = VK_TextureUnitMultiBind;
	renderer.TextureGet = VK_TextureGet;
	renderer.TextureCompressionSet = VK_Stub_TextureCompressionSet;
	renderer.TextureCreate2D = VK_TextureCreate2D;
	renderer.TexturesCreate = VK_TexturesCreate;
	renderer.TextureReplaceSubImageRGBA = VK_TextureReplaceSubImageRGBA;
	renderer.TextureSetFiltering = VK_TextureSetFiltering;
	renderer.TextureSetAnisotropy = VK_Stub_TextureSetAnisotropy;
	renderer.TextureLoadCubemapFace = VK_Stub_TextureLoadCubemapFace;

	// VAOs
	renderer.DeleteVAOs = VK_DeleteVAOs;
	renderer.GenVertexArray = VK_GenVertexArray;
	renderer.BindVertexArray = VK_BindVertexArray;
	renderer.BindVertexArrayElementBuffer = VK_Stub_BindVertexArrayElementBuffer;
	renderer.VertexArrayCreated = VK_VertexArrayCreated;

	// Sprites
	renderer.Prepare3DSprites = VK_Stub_Prepare3DSprites;
	renderer.Draw3DSprites = VK_Stub_Draw3DSprites;
	renderer.Draw3DSpritesInline = VK_Draw3DSpritesInline;

	// Scene triangles
	renderer.SceneTrisSupported = VK_Stub_SceneTrisSupported;
	renderer.DrawSceneTrisInline = VK_Stub_DrawSceneTrisInline;

	// Framebuffers
	renderer.RenderFramebuffers = VK_Stub_RenderFramebuffers;
	renderer.FramebufferCreate = VK_Stub_FramebufferCreate;

	// Programs
	renderer.ProgramsInitialise = VK_Stub_ProgramsInitialise;
	renderer.ProgramsShutdown = VK_Stub_ProgramsShutdown;
}

#endif // #ifdef RENDERER_OPTION_VULKAN
