// 3D world fragment shader.
#version 450

layout(location = 0) in vec2 in_texcoord;

layout(binding = 0) uniform sampler2D diffuse_texture;

layout(location = 0) out vec4 frag_colour;

void main()
{
	frag_colour = texture(diffuse_texture, in_texcoord);
}
