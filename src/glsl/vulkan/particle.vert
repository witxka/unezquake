// 3D sprite/particle vertex shader.
#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_texcoord;
layout(location = 2) in vec4 in_colour;

layout(push_constant) uniform ParticleConstants {
	mat4 mvp;
} particle;

layout(location = 0) out vec2 out_texcoord;
layout(location = 1) out vec4 out_colour;

void main()
{
	vec4 clip = particle.mvp * vec4(in_position, 1.0);

	// GL-style projection -> Vulkan clip space: Y points down, Z is [0,1]
	gl_Position = vec4(clip.x, -clip.y, (clip.z + clip.w) * 0.5, clip.w);
	out_texcoord = in_texcoord;
	out_colour = in_colour;
}
