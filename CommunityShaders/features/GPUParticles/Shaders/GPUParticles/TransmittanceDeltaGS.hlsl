struct Vertex { float4 position:SV_POSITION; float4 bounds:TEXCOORD1; nointerpolation uint4 identity:TEXCOORD0; };
// Reserve the full vector so identity and the array-slice system semantic do not share a register.
struct Pixel { float4 position:SV_POSITION; nointerpolation float4 identity:TEXCOORD0; uint slice:SV_RenderTargetArrayIndex; };
[maxvertexcount(4)]void main(point Vertex input[1],inout TriangleStream<Pixel> stream)
{
 if(input[0].identity.w==0)return;
 [unroll]for(uint corner=0;corner<4;++corner){
  float2 uv=float2((corner&1)?input[0].bounds.z:input[0].bounds.x,(corner&2)?input[0].bounds.w:input[0].bounds.y);
  Pixel o;o.position=float4(uv.x*2-1,1-uv.y*2,0,1);o.identity=float4(float2(input[0].identity.xy),0,0);o.slice=input[0].identity.z;stream.Append(o);
 }
 stream.RestartStrip();
}
