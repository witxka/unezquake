// Screen-space world outline, ported from fx_world_geometry.fragment.glsl.
// Samples the packed world normal/depth capture at the current frame-buffer
// pixel and its four neighbours, then draws an edge when normals differ or
// when the linear depth curvature is above the threshold.
//
// The capture is RGBA8: two octahedral normal bytes plus a 16-bit
// depth/surface-type value split across B (low) and A (high).  The five
// texels are fetched before any decoding, and the raw depth/normal bytes
// are compared first, so most pixels avoid the octahedral decode entirely.
#version 450

layout(set = 0, binding = 0) uniform sampler2D normal_texture;

layout(push_constant) uniform OutlineConstants {
	vec4 colour;       // rgb = outline colour
	vec4 params;       // x = scale, y = depth threshold in capture units, z = normal threshold
} outline;

layout(location = 0) out vec4 frag_colour;

vec2 oct_wrap(vec2 v)
{
	return (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

vec3 oct_decode(vec2 e)
{
	vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
	if (n.z < 0.0) {
		n.xy = oct_wrap(n.xy);
	}
	return normalize(n);
}

// B = low byte, A = high byte.  The two bytes form a 16-bit value: the
// low 15 bits are depth * 32767/far, and a value with the top bit set
// stores the negative surface-type sentinel (32768 + type).  This returns
// the value scaled by 32767/255 so the positive branch is just b + a*256
// and the curvature threshold can be scaled once on the CPU.
float depth_scaled(vec4 texel)
{
	float r = texel.b + texel.a * 256.0;
	if (r >= 32768.0 / 255.0) {
		return -(r - 32768.0 / 255.0) * 32767.0;
	}
	return r;
}

bool depth_valid(vec4 texel)
{
	return texel.b != 0.0 || texel.a != 0.0;
}

bool depth_equal(vec4 a, vec4 b)
{
	return a.b == b.b && a.a == b.a;
}

bool normal_bytes_differ(vec4 a, vec4 b)
{
	return a.r != b.r || a.g != b.g;
}

bool normal_differs(vec3 center_normal, vec4 neighbor)
{
	return dot(center_normal, oct_decode(neighbor.rg * 2.0 - 1.0)) < outline.params.z;
}

vec4 fetch_texel(ivec2 coords, ivec2 size)
{
	// Clamp the fetch so all five loads can be issued together, then zero
	// the result for out-of-range coordinates like texelFetch in GL.
	ivec2 clamped = clamp(coords, ivec2(0), size - 1);
	vec4 texel = texelFetch(normal_texture, clamped, 0);

	if (any(notEqual(clamped, coords))) {
		return vec4(0.0);
	}
	return texel;
}

void main()
{
	ivec2 size = textureSize(normal_texture, 0);
	ivec2 coords = ivec2(gl_FragCoord.xy);

	int scale = max(1, int(outline.params.x));
	ivec2 offset_x = ivec2(scale, 0);
	ivec2 offset_y = ivec2(0, scale);

	vec4 center, left, right, up, down;
	if (coords.x >= scale && coords.y >= scale &&
		coords.x + scale < size.x && coords.y + scale < size.y)
	{
		// Interior: fetch directly so the five loads are issued together
		// without any bounds arithmetic.
		center = texelFetch(normal_texture, coords, 0);
		left   = texelFetch(normal_texture, coords - offset_x, 0);
		right  = texelFetch(normal_texture, coords + offset_x, 0);
		up     = texelFetch(normal_texture, coords - offset_y, 0);
		down   = texelFetch(normal_texture, coords + offset_y, 0);
	}
	else
	{
		center = fetch_texel(coords, size);
		left   = fetch_texel(coords - offset_x, size);
		right  = fetch_texel(coords + offset_x, size);
		up     = fetch_texel(coords - offset_y, size);
		down   = fetch_texel(coords + offset_y, size);
	}

	// Sky and other cleared pixels have a zero depth.  A pixel whose depth
	// matches all four neighbours cannot produce an outline either.
	if (!depth_valid(center) ||
		(depth_equal(center, left) && depth_equal(center, right) &&
		 depth_equal(center, up) && depth_equal(center, down))) {
		frag_colour = vec4(0.0);
		return;
	}

	bool left_diff = depth_valid(left) && normal_bytes_differ(center, left);
	bool right_diff = depth_valid(right) && normal_bytes_differ(center, right);
	bool up_diff = depth_valid(up) && normal_bytes_differ(center, up);
	bool down_diff = depth_valid(down) && normal_bytes_differ(center, down);

	if (left_diff || right_diff || up_diff || down_diff) {
		// Equal stored bytes decode to the same unit vector (dot == 1), so
		// only decode the normals when a neighbour's bytes differ.
		vec3 center_normal = oct_decode(center.rg * 2.0 - 1.0);

		if ((left_diff && normal_differs(center_normal, left)) ||
			(right_diff && normal_differs(center_normal, right)) ||
			(up_diff && normal_differs(center_normal, up)) ||
			(down_diff && normal_differs(center_normal, down)))
		{
			frag_colour = vec4(outline.colour.rgb, 1.0);
			return;
		}
	}

	float threshold = outline.params.y;
	float center_depth = depth_scaled(center);
	float left_depth = depth_scaled(left);
	float right_depth = depth_scaled(right);
	float up_depth = depth_scaled(up);
	float down_depth = depth_scaled(down);

	bool z_diff = abs((right_depth - center_depth) - (center_depth - left_depth)) > threshold;
	bool z_diff2 = abs((down_depth - center_depth) - (center_depth - up_depth)) > threshold;

	if ((depth_valid(left) && depth_valid(right) && z_diff) ||
		(depth_valid(down) && depth_valid(up) && z_diff2))
	{
		frag_colour = vec4(outline.colour.rgb, 1.0);
		return;
	}

	frag_colour = vec4(0.0);
}
