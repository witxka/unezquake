// Simple 2D image/quad fragment shader (WIP; compiled to SPIR-V at build time).
#version 450

layout(location = 0) in vec2 out_tex;
layout(location = 1) in vec4 out_colour;

layout(set = 0, binding = 0) uniform sampler2D texture_sampler;

layout(location = 0) out vec4 frag_colour;

void main()
{
	frag_colour = out_colour * texture(texture_sampler, out_tex);
}
