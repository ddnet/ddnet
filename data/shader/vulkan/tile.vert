#version 450
#extension GL_ARB_separate_shader_objects : enable

layout (location = 0) in uint inVertexX;
#ifdef TW_TILE_TEXTURED
layout (location = 1) in uvec2 inVertexTexCoord;
#endif

layout(push_constant) uniform SPosBO {
	layout(offset = 0) uniform mat4x2 gPos;
	layout(offset = 32) uniform float gY;
} gPosBO;

#ifdef TW_TILE_TEXTURED
layout (location = 0) noperspective out vec3 TexCoord;
#endif

void main()
{
	// Corners are ordered top left, top right, bottom right, bottom left.
	uint Corner = uint(gl_VertexIndex) & 3u;
	vec2 CornerOffset = vec2(float(Corner == 1u || Corner == 2u), float(Corner >= 2u));
	vec2 Pos = vec2(float(inVertexX), gPosBO.gY) + CornerOffset;
	gl_Position = vec4(gPosBO.gPos * vec4(Pos * 32.0, 0.0, 1.0), 0.0, 1.0);

#ifdef TW_TILE_TEXTURED
	uint UV = inVertexTexCoord.x >> (Corner * 2u);
	TexCoord = vec3(float(UV & 1u), float((UV >> 1u) & 1u), float(inVertexTexCoord.y));
#endif
}
