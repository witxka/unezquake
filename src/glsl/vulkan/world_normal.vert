// 3D world vertex shader with the world-outline normal/depth output.
#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_texcoord;
layout(location = 2) in vec3 in_normal;

layout(push_constant) uniform WorldNormalConstants {
	mat4 mvp;
	vec4 params;       // x = far-plane z, y = surface type (0 = regular)
} world;

layout(location = 0) out vec2 out_texcoord;
layout(location = 1) flat out vec3 out_normal;
layout(location = 2) out float out_depth;

void main()
{
	vec4 clip = world.mvp * vec4(in_position, 1.0);

	// GL-style projection -> Vulkan clip space: Y points down, Z is [0,1]
	gl_Position = vec4(clip.x, -clip.y, (clip.z + clip.w) * 0.5, clip.w);
	out_texcoord = in_texcoord;
	out_normal = in_normal;

	// Matches draw_world.fragment.glsl: UnClipped.z is the view-space z, and
	// clip.w is its magnitude for a GL-style perspective projection.
	out_depth = abs(clip.w / world.params.x);
}
