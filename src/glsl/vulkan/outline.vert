// 3D alias model outline vertex shader.
//
// The regular alias pass emits the model geometry once; this pass reuses
// that vertex range and extrudes it along the model-space normals.  Doing
// the offset here avoids a second CPU vertex pass and a second upload.
#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_texcoord;
layout(location = 2) in vec3 in_normal;

layout(push_constant) uniform OutlineConstants {
	mat4 mvp;
	vec4 colour;       // rgb = outline colour, w = use player colours
	vec4 top_colour;   // w = view-weapon model (always top colour)
	vec4 bottom_colour; // w = normal-extrusion scale
} outline;

layout(location = 0) out vec2 out_texcoord;

void main()
{
	vec4 clip = outline.mvp * vec4(in_position + in_normal * outline.bottom_colour.w, 1.0);

	// GL-style projection -> Vulkan clip space: Y points down, Z is [0,1]
	gl_Position = vec4(clip.x, -clip.y, (clip.z + clip.w) * 0.5, clip.w);
	out_texcoord = in_texcoord;
}
