// Covers the viewport, which CWindowDropletRealizer places on the copied area. Four vertices, a triangle strip, no buffers.
float4 main(uint id : SV_VertexID) : SV_Position
{
	float2 uv = float2(id & 1, id >> 1);
	return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}
