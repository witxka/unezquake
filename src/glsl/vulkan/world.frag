// 3D world fragment shader.
#version 450

layout(location = 0) in vec2 in_texcoord;

layout(binding = 0) uniform sampler2D diffuse_texture;

layout(push_constant) uniform WorldConstants {
	mat4 mvp;
	vec4 colour;
	vec4 params;       // x = mode (0 = texture, 1 = flat colour, 2 = tinted texture), y = sRGB target
} world;

layout(location = 0) out vec4 frag_colour;

vec3 srgb_to_linear(vec3 colour)
{
	vec3 low = colour / 12.92;
	vec3 high = pow((colour + 0.055) / 1.055, vec3(2.4));
	return mix(low, high, greaterThanEqual(colour, vec3(0.04045)));
}

void main()
{
	float mode = world.params.x;

	if (mode > 0.5 && mode < 1.5) {
		vec3 colour = world.colour.rgb;
		if (world.params.y > 0.5) {
			colour = srgb_to_linear(colour);
		}
		frag_colour = vec4(colour, world.colour.a);
	}
	else {
		vec4 tex = texture(diffuse_texture, in_texcoord);
		if (mode > 1.5) {
			vec3 colour = tex.rgb * world.colour.rgb;
			if (world.params.y > 0.5) {
				colour = srgb_to_linear(colour);
			}
			frag_colour = vec4(colour, tex.a * world.colour.a);
		}
		else {
			frag_colour = tex;
		}
	}
}
