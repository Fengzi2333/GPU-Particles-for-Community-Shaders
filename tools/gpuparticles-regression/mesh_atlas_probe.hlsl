struct SurfaceGpu
{
    float4 baseOpacity;
    float4 emission;
    float4 parameters;
    float4 normalParameters;
    uint4 textures0;
    uint4 textures1;
    uint4 channelsAndFlags;
};
Texture2DArray<float4> Base : register(t0);
Texture2DArray<float4> Opacity : register(t1);
StructuredBuffer<SurfaceGpu> Surfaces : register(t2);
RWStructuredBuffer<float4> Results : register(u0);
[numthreads(3, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint slice = Surfaces[id.x].textures0.x;
#ifdef NEGATIVE_SLICE_ZERO
    slice = 0;
#endif
    uint width, height, layers, levels;
    Opacity.GetDimensions(0, width, height, layers, levels);
    Results[id.x * 2] = Base.Load(int4(0, 0, slice, 0));
    Results[id.x * 2 + 1] = Opacity.Load(int4(0, 0, Surfaces[id.x].textures0.y, levels - 1));
}
