// 3D world fragment shader: colour to the scene, a packed world-outline
// texel to the capture attachment (gl_outline & 2).
//
// One RGBA8 texel holds:
//   R,G : octahedral normal, stored as unorm bytes
//   B,A : a 16-bit depth/surface-type value (low byte, high byte)
//
// Depth is a 15-bit normalized value scaled by the far plane, matching the
// GL capture's R16F alpha to well within its outline threshold.  Surface
// type sentinels set the high bit and store the type in the low bits, so
// the outline shader still sees the exact negative -type value it expects.
//
// The outline reads this texture five times per output pixel; halving the
// captured bytes from RGBA16F halves that texture bandwidth, and the bytes
// are decoded with plain float math (no pack/unpack intrinsics).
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

vec2 oct_wrap(vec2 v)
{
	return (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

vec2 oct_encode(vec3 n)
{
	n /= abs(n.x) + abs(n.y) + abs(n.z);
	vec2 e = n.z >= 0.0 ? n.xy : oct_wrap(n.xy);
	return clamp(e, vec2(-1.0), vec2(1.0));
}

void main()
{
	float type = world.params.y;

	frag_colour = texture(diffuse_texture, in_texcoord);

	// Mirrors draw_world.fragment.glsl: turbulent surfaces store a negative
	// surface type so they are outlined against regular geometry.
	uint packed;
	if (type > 0.0) {
		packed = 32768u + uint(type);
	} else {
		packed = uint(clamp(in_depth, 0.0, 1.0) * 32767.0 + 0.5);
	}

	vec2 oct = oct_encode(normalize(in_normal)) * 0.5 + 0.5;
	float lo = float(packed & 0xFFu) / 255.0;
	float hi = float((packed >> 8) & 0xFFu) / 255.0;

	frag_normal = vec4(oct, lo, hi);
}
