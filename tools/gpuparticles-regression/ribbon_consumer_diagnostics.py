"""Isolated compiler diagnostics experiments, never modifies production sources."""
import ribbon_consumer_gpu as h
import json
# Replay the preserved diagnostic source, not a rewritten current implementation.
source=(h.OUT/'diagnostic-control/GPUParticles/RibbonRender.hlsli').read_text(encoding='utf-8')
variants={
 'control':source,
 'explicit-empty':source.replace('VSOutput output=(VSOutput)0; output.positionCS=float4(0,0,0,1);','VSOutput output; output.positionCS=float4(0,0,0,1);output.uv=0;output.color=0;output.screenUV=0;output.positionWS=0;output.cameraWS=0;output.viewPos=0;output.emitterIndex=0;output.particleCenterWS=0;output.pointLighting=0;output.ribbonTile=0;'),
 'initialize-edge-outs':source.replace('float3 offsetA,offsetB; float4 colorA,colorB;','float3 offsetA=0,offsetB=0; float4 colorA=0,colorB=0;'),
 'explicit-curves':source.replace('[unroll] for(uint key=0;key<4;++key) {material.sizeKeys[key]=emitter.sizeKeys[key];material.colorKeys[key]=emitter.colorKeys[key];}','material.sizeKeys[0]=emitter.sizeKeys[0];material.sizeKeys[1]=emitter.sizeKeys[1];material.sizeKeys[2]=emitter.sizeKeys[2];material.sizeKeys[3]=emitter.sizeKeys[3];material.colorKeys[0]=emitter.colorKeys[0];material.colorKeys[1]=emitter.colorKeys[1];material.colorKeys[2]=emitter.colorKeys[2];material.colorKeys[3]=emitter.colorKeys[3];'),
 'constant-material':source.replace('RibbonEdge(segment.endpointA,a,config,material,offsetA,colorA);','offsetA=float3(1,0,0);colorA=1;').replace('RibbonEdge(segment.endpointB,b,config,material,offsetB,colorB);','offsetB=float3(1,0,0);colorB=1;'),
 'early-constant-return':source.replace('if(plane!=0 || (RibbonPublication.w&1u)==0) return output;','return output;'),
}
empty_helper='VSOutput RibbonEmpty(){VSOutput result=(VSOutput)0;result.positionCS=float4(0,0,0,1);return result;}\n'
head,tail=source.rsplit('return output;',1)
variants['immutable-empty-returns']=empty_helper+head.replace('return output;','return RibbonEmpty();')+'return output;'+tail
void_source=source.replace('VSOutput RibbonRender(uint vertexID,uint segmentIndex,uint plane)','void RibbonRenderPrepared(uint vertexID,uint segmentIndex,uint plane,out VSOutput output)').replace('VSOutput output=(VSOutput)0; output.positionCS','output=(VSOutput)0; output.positionCS').replace('return output;','return;')
variants['out-parameter']=void_source+'\nVSOutput RibbonRender(uint vertexID,uint segmentIndex,uint plane){VSOutput result=(VSOutput)0;RibbonRenderPrepared(vertexID,segmentIndex,plane,result);return result;}\n'
for field,value in [('positionCS','float4(0,0,0,1)'),('uv','0'),('color','0'),('screenUV','0'),('positionWS','0'),('cameraWS','0'),('viewPos','0'),('emitterIndex','0'),('particleCenterWS','0'),('pointLighting','0'),('ribbonTile','0')]:
    before,after=source.rsplit('return output;',1)
    variants['constant-output-'+field]=before+'output.'+field+'='+value+';return output;'+after
results=[]
for name,text in variants.items():
    folder=h.OUT/('diagnostic-'+name);(folder/'GPUParticles').mkdir(parents=True,exist_ok=True);(folder/'GPUParticles/RibbonRender.hlsli').write_text(text,encoding='utf-8')
    binary=h.g.compile_shader('diagnostic-'+name,h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER',),extra_include=folder)
    warnings=[line for line in binary.with_suffix('.log').read_text(errors='replace').splitlines() if 'warning' in line]
    results.append({'variant':name,'warnings':warnings});print(name,len(warnings))
(h.OUT/'compiler-diagnostics.json').write_text(json.dumps(results,indent=2)+'\n',encoding='utf-8')
