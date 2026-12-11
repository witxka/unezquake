// Screen-space world outline, ported from fx_world_geometry.fragment.glsl.
// Samples the world normal/depth capture at the current frame-buffer pixel
// and its four neighbours, then draws an edge when normals differ or when
// the linear depth curvature is above the threshold.
#version 450

layout(set = 0, binding = 0) uniform sampler2D normal_texture;

layout(push_constant) uniform OutlineConstants {
	vec4 colour;       // rgb = outline colour
	vec4 params;       // x = scale, y = depth threshold, z = normal threshold, w = far-plane z
} outline;

layout(location = 0) out vec4 frag_colour;

vec4 sample_texel(ivec2 coords, ivec2 size)
{
	// texelFetch out of bounds returns zero in GL; emulate it because the
	// sampler would otherwise clamp to the edge.
	if (any(lessThan(coords, ivec2(0))) || any(greaterThanEqual(coords, size))) {
		return vec4(0.0);
	}
	return texelFetch(normal_texture, coords, 0);
}

bool vec_nequ(vec3 a, vec3 b)
{
	return dot(a, b) < outline.params.z;
}

void main()
{
	ivec2 size = textureSize(normal_texture, 0);
	ivec2 coords = ivec2(gl_FragCoord.xy);

	int scale = max(1, int(outline.params.x));
	ivec2 offset_x = ivec2(scale, 0);
	ivec2 offset_y = ivec2(0, scale);

	vec4 center = sample_texel(coords, size);
	vec4 left   = sample_texel(coords - offset_x, size);
	vec4 right  = sample_texel(coords + offset_x, size);
	vec4 up     = sample_texel(coords - offset_y, size);
	vec4 down   = sample_texel(coords + offset_y, size);

	bool ignore = center.a == left.a && center.a == right.a && center.a == up.a && center.a == down.a;
	if (ignore) {
		frag_colour = vec4(0.0);
		return;
	}

	if (center.a == 0.0) {
		frag_colour = vec4(0.0);
		return;
	}

	if ((left.a  != 0.0 && vec_nequ(center.rgb, left.rgb )) ||
		(right.a != 0.0 && vec_nequ(center.rgb, right.rgb)) ||
		(up.a    != 0.0 && vec_nequ(center.rgb, up.rgb   )) ||
		(down.a  != 0.0 && vec_nequ(center.rgb, down.rgb )))
	{
		frag_colour = vec4(outline.colour.rgb, 1.0);
		return;
	}

	float z_far = outline.params.w;
	bool z_diff = z_far * abs((right.a - center.a) - (center.a - left.a)) > outline.params.y;
	bool z_diff2 = z_far * abs((down.a - center.a) - (center.a - up.a)) > outline.params.y;

	if (center.a != 0.0 && (
		(left.a != 0.0 && right.a != 0.0 && z_diff) ||
		(down.a != 0.0 && up.a != 0.0 && z_diff2)))
	{
		frag_colour = vec4(outline.colour.rgb, 1.0);
		return;
	}

	frag_colour = vec4(0.0);
}
