// 3D sprite/particle fragment shader.
#version 450

layout(location = 0) in vec2 in_texcoord;
layout(location = 1) in vec4 in_colour;

layout(binding = 0) uniform sampler2D diffuse_texture;

layout(location = 0) out vec4 frag_colour;

void main()
{
	frag_colour = in_colour * texture(diffuse_texture, in_texcoord);
}
