// Screen-space gamma/contrast correction matching the palette path of the
// OpenGL post_process_screen shader:
//   result.rgb = pow(result.rgb * contrast, vec3(gamma));
// GL evaluates that formula directly on display-referred framebuffer bytes
// (without sRGB encode) when vid_gammacorrection is off.  When the Vulkan
// surface uses an sRGB format, sampling the offscreen scene decodes those
// bytes to linear and the swapchain encodes the output again, so convert the
// sample back to the display domain before applying the GL formula, then
// convert the result back to linear for the sRGB swapchain write.
// The scene is sampled 1:1 with texelFetch so the offscreen target and the
// swapchain stay pixel-aligned.
#version 450

layout(set = 0, binding = 0) uniform sampler2D scene_texture;

layout(push_constant) uniform PostProcessConstants {
	vec4 params; // x = gamma, y = contrast, z = sRGB surface flag
} postprocess;

layout(location = 0) out vec4 frag_colour;

vec3 linear_to_srgb(vec3 colour)
{
	vec3 low = colour * 12.92;
	vec3 high = 1.055 * pow(colour, vec3(1.0 / 2.4)) - 0.055;
	return mix(low, high, greaterThanEqual(colour, vec3(0.0031308)));
}

vec3 srgb_to_linear(vec3 colour)
{
	vec3 low = colour / 12.92;
	vec3 high = pow((colour + 0.055) / 1.055, vec3(2.4));
	return mix(low, high, greaterThanEqual(colour, vec3(0.04045)));
}

void main()
{
	ivec2 size = textureSize(scene_texture, 0);
	ivec2 coords = ivec2(gl_FragCoord.xy);
	vec4 result = texelFetch(scene_texture, clamp(coords, ivec2(0), size - 1), 0);
	vec3 colour = result.rgb;
	bool srgb = postprocess.params.z > 0.5;

	if (srgb) {
		colour = linear_to_srgb(colour);
	}

	// Matches GL's palette post-process (and its BrightenScreen multiply when
	// vid_software_palette is off, where gamma is forced to 1).
	colour = max(colour * postprocess.params.y, vec3(0.0));
	colour = pow(colour, vec3(postprocess.params.x));
	colour = clamp(colour, vec3(0.0), vec3(1.0));

	if (srgb) {
		colour = srgb_to_linear(colour);
	}

	frag_colour = vec4(colour, 1.0);
}
