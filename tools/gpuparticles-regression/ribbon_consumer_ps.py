"""Compile real RenderPS and an observable adapter around its exact MaterialInputs sampler."""
import ribbon_consumer_gpu as h
from pathlib import Path
relative=h.cases.PREFIX+'RenderPS.hlsl'
for name,defines in [('new',('GPUPARTICLES_RIBBON_RENDER',)),('old',())]:
    binary=h.g.compile_shader('ps-offscreen-'+name,relative,'ps_5_0',defines)
    (h.OUT/('ps-offscreen-'+name+'.bin')).write_bytes(binary.read_bytes())
text=(h.ROOT/relative).read_text(encoding='utf-8').replace('float4 main(PSInput input) : SV_TARGET','float4 SpriteMainNotEntry(PSInput input) : SV_TARGET')
text+='''
float4 main(PSInput input) : SV_TARGET {
 float2 gradientX=ddx(input.uv),gradientY=ddy(input.uv);
 EmitterRenderData data=emitterRenderData[input.emitterIndex];
 GPUParticlesMaterialInputs material=GPUParticles_SampleMaterial(data.materialBaseOpacity,data.materialEmission,data.materialParams.x,data.materialTextureIndices,input.uv,input.color,true,(uint)data.materialParams.y,0,input.ribbonTile!=0,gradientX,gradientY);
 return float4(material.baseColor.r,material.opacity,material.opticalDepth,material.emission.r);
}
'''
source=h.OUT/'material-observable-ps.hlsl';source.write_text(text,encoding='utf-8')
binary=h.g.compile_shader('ps-four-material-inputs',str(source),'ps_5_0',('GPUPARTICLES_RIBBON_RENDER',))
(h.OUT/'ps-offscreen-material.bin').write_bytes(binary.read_bytes())
