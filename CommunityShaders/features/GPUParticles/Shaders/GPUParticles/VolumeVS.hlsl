float4 main(uint vertex : SV_VertexID) : SV_POSITION
{
 return float4(vertex == 2 ? 3.0f : -1.0f, vertex == 1 ? 3.0f : -1.0f, 0, 1);
}
