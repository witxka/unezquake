// 3D world fragment shader: colour to the scene, normal+depth to the
// world-outline capture attachment (gl_outline & 2).
#version 450

layout(location = 0) in vec2 in_texcoord;
layout(location = 1) flat in vec3 in_normal;
layout(location = 2) in float in_depth;

layout(push_constant) uniform WorldNormalConstants {
	mat4 mvp;
	vec4 params;       // x = far-plane z, y = surface type (0 = regular)
} world;

layout(binding = 0) uniform sampler2D diffuse_texture;

layout(location = 0) out vec4 frag_colour;
layout(location = 1) out vec4 frag_normal;

void main()
{
	float type = world.params.y;

	frag_colour = texture(diffuse_texture, in_texcoord);

	// Mirrors draw_world.fragment.glsl: turbulent surfaces store a negative
	// surface type so they are outlined against regular geometry.
	frag_normal = vec4(in_normal, type > 0.0 ? -type : in_depth);
}
