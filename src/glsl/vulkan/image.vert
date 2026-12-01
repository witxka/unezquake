// Simple 2D image/quad vertex shader (WIP; compiled to SPIR-V at build time).
#version 450

layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec2 in_tex;
layout(location = 2) in vec4 in_colour;

layout(location = 0) out vec2 out_tex;
layout(location = 1) out vec4 out_colour;

void main()
{
	// GL-style projection -> Vulkan clip space: Y points down.
	gl_Position = vec4(in_pos.x, -in_pos.y, 0.0, 1.0);
	out_tex = in_tex;
	out_colour = in_colour;
}
