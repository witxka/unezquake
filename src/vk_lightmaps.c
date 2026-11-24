/*
Copyright (C) 1996-1997 Id Software, Inc.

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

#ifdef RENDERER_OPTION_VULKAN

#include "quakedef.h"
#include "gl_model.h"

void VK_CreateLightmapTextures(void)
{
}

void VK_UploadLightmap(int textureUnit, int lightmapnum)
{
	(void)textureUnit; (void)lightmapnum;
}

void VK_BuildLightmap(int lightmapnum)
{
	(void)lightmapnum;
}

/* TODO: lightmap uploads, dynamic lightmaps (WIP) */
void VK_Stub_LightmapFrameInit(void)
{
}

void VK_Stub_RenderDynamicLightmaps(msurface_t* surf, qbool world)
{
	(void)surf; (void)world;
}

void VK_Stub_InvalidateLightmapTextures(void)
{
}

void VK_Stub_LightmapShutdown(void)
{
}

#endif // #ifdef RENDERER_OPTION_VULKAN
