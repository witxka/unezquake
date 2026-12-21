// 3D world vertex shader.
#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_texcoord;

layout(push_constant) uniform WorldConstants {
	mat4 mvp;
	vec4 colour;
	vec4 params;       // x = mode (0 = texture, 1 = flat colour, 2 = tinted texture), y = sRGB target
} world;

layout(location = 0) out vec2 out_texcoord;

void main()
{
	vec4 clip = world.mvp * vec4(in_position, 1.0);

	// GL-style projection -> Vulkan clip space: Y points down, Z is [0,1]
	gl_Position = vec4(clip.x, -clip.y, (clip.z + clip.w) * 0.5, clip.w);
	out_texcoord = in_texcoord;
}
