layout (location = 0) in uint inVertexX;
#ifdef TW_TILE_TEXTURED
layout (location = 1) in uvec2 inVertexTexCoord;
#endif

uniform mat4x2 gPos;
uniform float gY;

#ifdef TW_TILE_TEXTURED
noperspective out vec3 TexCoord;
#endif

void main()
{
	// Corners are ordered top left, top right, bottom right, bottom left.
	uint Corner = uint(gl_VertexID) & 3u;
	vec2 CornerOffset = vec2(float(Corner == 1u || Corner == 2u), float(Corner >= 2u));
	vec2 Pos = vec2(float(inVertexX), gY) + CornerOffset;
	gl_Position = vec4(gPos * vec4(Pos * 32.0, 0.0, 1.0), 0.0, 1.0);

#ifdef TW_TILE_TEXTURED
	uint UV = inVertexTexCoord.x >> (Corner * 2u);
	TexCoord = vec3(float(UV & 1u), float((UV >> 1u) & 1u), float(inVertexTexCoord.y));
#endif
}
