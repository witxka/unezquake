// 3D alias model outline fragment shader.
#version 450

layout(location = 0) in vec2 in_texcoord;

layout(push_constant) uniform OutlineConstants {
	mat4 mvp;
	vec4 colour;       // rgb = outline colour, w = use player colours
	vec4 top_colour;   // w = view-weapon model (always top colour)
	vec4 bottom_colour;
} outline;

layout(location = 0) out vec4 frag_colour;

// Mirrors texture_coord_is_on_legs() in draw_aliasmodel.fragment.glsl
bool on_legs(vec2 texcoord)
{
	return texcoord.y >= 0.42 && texcoord.y <= 1.0 &&
		((texcoord.x >= 0.19 && texcoord.x <= 0.4) ||
		 (texcoord.x >= 0.69 && texcoord.x <= 0.9));
}

void main()
{
	vec4 colour = outline.colour;

	if (colour.w != 0.0) {
		colour = (outline.top_colour.w != 0.0 || !on_legs(in_texcoord)) ? outline.top_colour : outline.bottom_colour;
	}
	frag_colour = vec4(colour.rgb, 1.0);
}
