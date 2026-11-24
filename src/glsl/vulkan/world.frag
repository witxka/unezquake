// 3D world fragment shader (WIP; textured rendering not implemented yet,
// so a checkerboard based on the surface texture coordinates stands in for
// the texture so the geometry is clearly visible).
#version 450

layout(location = 0) in vec2 in_texcoord;

layout(location = 0) out vec4 frag_colour;

void main()
{
	vec2 cell = floor(in_texcoord / 32.0);
	float checker = mod(cell.x + cell.y, 2.0);
	vec3 base = mix(vec3(0.28, 0.32, 0.40), vec3(0.62, 0.58, 0.50), checker);

	frag_colour = vec4(base, 1.0);
}
