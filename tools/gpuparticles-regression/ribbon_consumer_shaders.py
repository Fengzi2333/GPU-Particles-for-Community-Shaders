"""Targeted consumer variants only; no global shader gate or prepare side effects."""
import ribbon_consumer_gpu as h
import json,hashlib
p=h.cases.PREFIX
def run():
    results=[]
    variants=[('vs-additive','RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER=1',)),('vs-sorted','RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER=1','GPUPARTICLES_SORTED_LIST=1')),('vs-cross','RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER=1','GPUPARTICLES_SORTED_LIST=1','GPUPARTICLES_CROSS_BILLBOARD=1'))]
    for mask in range(16):
        light=[name for bit,name in enumerate(['IBL','SSGI','VOLUMETRIC_SHADOWS','SKYLIGHTING']) if mask&(1<<bit)]
        for probe in range(2):
            defs=['GPUPARTICLES_RIBBON_RENDER=1']+light+(['GPUPARTICLES_CLIP_PROBE=1'] if probe else [])
            variants.append((f'ps-{mask}-{probe}','RenderPS.hlsl','ps_5_0',tuple(defs)))
    for stage in ['RibbonChainCS','RibbonPrepareCS','RibbonSegmentsCS','RibbonSortBuildCS','RibbonPointLightingCS']:
        variants.append((stage,stage+'.hlsl','cs_5_0',()))
    variants += [('point-inverse','RibbonPointLightingCS.hlsl','cs_5_0',('INVERSE_SQUARE_LIGHTING=1',)),('chain-reset','RibbonChainCS.hlsl','cs_5_0',('GPUPARTICLES_RIBBON_RESET=1',)),('emit-chain','EmitCS.hlsl','cs_5_0',('GPUPARTICLES_RIBBON_CHAIN=1',))]
    for name,file,profile,defs in variants:
        binary=h.g.compile_shader('consumer-'+name,p+file,profile,defs,
                                  extra_include=h.ROOT/'CommunityShaders/features/Light Limit Fix/Shaders')
        log=binary.with_suffix('.log').read_text(errors='replace')
        unexpected=[line for line in log.splitlines() if 'warning' in line and not ('warning X4000' in line and ('ExponentialHeightFog.hlsli' in line or 'EmitCS.hlsl' in line))]
        assert not unexpected,(name,unexpected)
        results.append({'variant':name,'file':file,'profile':profile,'defines':defs,'sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),'binary':str(binary.relative_to(h.OUT)),'warnings':[line for line in log.splitlines() if 'warning' in line]})
    (h.OUT/'shaders.json').write_text(json.dumps({'status':'PASS','variants':results},indent=2)+'\n',encoding='utf-8')
    print('PASS',len(results),'targeted runtime variants; warnings',sum(len(r['warnings']) for r in results))
if __name__=='__main__':run()
