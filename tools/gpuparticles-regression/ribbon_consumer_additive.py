"""R3-01 fixture inputs + exact production additive-loop/binder extraction."""
import ribbon_consumer_gpu as h
from pathlib import Path
import sys,hashlib,json
label=sys.argv[1]
assert label in ('red','green')
out=h.OUT/'fix1'/label;out.mkdir(parents=True,exist_ok=True)
h.OUT=out;h.g.OUT=out
root=h.ROOT;source=(root/'CommunityShaders/src/Features/GPUParticles.cpp').read_text(encoding='utf-8')
start=source.index('\t\tfor (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {',source.index('// The additive emitters first',source.index('void GPUParticles::Draw()')))
end=source.index('\n\t\t// Then the alpha groups',start)
loop=source[start:end]
(out/'additive-loop.h').write_text(loop,encoding='utf-8')
render=(root/'CommunityShaders/src/Features/GPUParticlesRibbonRender.h').read_text(encoding='utf-8')
start=render.index('bool GPUParticles::BindRibbonDraw(');end=render.index('\n}\n',start)+3
(out/'actual-binder.h').write_text(render[start:end],encoding='utf-8')
# All preparation data is an explicit fixture boundary. No correct main SRV is supplied to VS t0.
g=h.g;p=h.cases.p
for name,file,profile,defs in [('ribbon','RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER',)),('legacy','RenderVS.hlsl','vs_5_0',()),('prepare','RibbonPrepareCS.hlsl','cs_5_0',())]:
    binary=g.compile_shader('fix1-additive-'+label+'-'+name,h.cases.PREFIX+file,profile,defs)
    (out/(name+'.dxbc')).write_bytes(binary.read_bytes())
for source_kind in range(2):
    for order in range(3):
        ribbon_index=1 if order==1 else 0;old_index=0 if order==1 else 1
        main=bytearray(g.particle((10.,20.,30.),size=3,emitter=ribbon_index)+g.particle((14.,20.,30.),size=4,emitter=ribbon_index)+g.particle((30.,0.,10.),size=.5,emitter=old_index))
        g.putf(main,36,.25,.5,.75);g.putf(main,100,.5,.25,1);g.putf(main,164,.6,.7,.8)
        prefix=f'{source_kind}-{order}-'
        (out/(prefix+'main.bin')).write_bytes(main)
        poison=bytearray(main);g.putf(poison,0,-100,-200,-300);g.putf(poison,64,-400,-500,-600);g.putf(poison,32,9,.9,.8,.7);g.putf(poison,96,10,.9,.8,.7)
        (out/(prefix+'poison.bin')).write_bytes(poison)
        config=bytearray(p.configuration(source=source_kind,capacity=2,subdivisions=1,emitter_index=ribbon_index,spawn=0));g.putu(config,4,1);g.putf(config,96,0,1,0)
        (out/(prefix+'configs.bin')).write_bytes(config)
        endpoints=p.endpoint((10.,20.,30.),tangent=(1.,0.,0.),next_slot=1)+p.endpoint((14.,20.,30.),tangent=(1.,0.,0.),previous=0,connected=1)
        if source_kind==0:endpoints+=bytes(64)
        (out/(prefix+'endpoints.bin')).write_bytes(bytes(len(endpoints)))
        history=p.history_point((10.,20.,30.),sequence=100,next_slot=1,length=0)+p.history_point((14.,20.,30.),sequence=101,previous=0,flags=3,arc=(4.,0.),length=1)+bytes(64)
        (out/(prefix+'history.bin')).write_bytes(history)
        slots=p.chain_slot(sequence=100,next_slot=1,start=0,end=1)+p.chain_slot(sequence=101,previous=0,connected=1,arc=(4.,0.),start=0,end=1)
        (out/(prefix+'slots.bin')).write_bytes(slots)
        (out/(prefix+'stream.bin')).write_bytes(p.stream(head=0,tail=1,count=2,last=101))
        (out/(prefix+'ribbon-emitter.bin')).write_bytes(g.emitter(size=2,quota=2 if source_kind else 0,index=ribbon_index))
        (out/(prefix+'old-emitter.bin')).write_bytes(g.emitter(size=2,quota=1,base=2,index=old_index))
(out/'segments.bin').write_bytes(g.u4([0,1,0,1])+bytes(16))
(out/'draw.bin').write_bytes(h.cases.ribbon_draw(entries=2))
(out/'frame.bin').write_bytes(g.frame())
paths=['CommunityShaders/src/Features/GPUParticles.cpp','CommunityShaders/src/Features/GPUParticlesRibbonRender.h','CommunityShaders/src/Features/GPUParticlesStateBackup.h','CommunityShaders/src/Features/Effects11/D3D11StateBackup.h',h.cases.PREFIX+'RenderVS.hlsl',h.cases.PREFIX+'RibbonRender.hlsli',h.cases.PREFIX+'MaterialInputs.hlsli','tools/gpuparticles-regression/ribbon_consumer_additive.cpp','tools/gpuparticles-regression/ribbon_consumer_additive.py','tools/gpuparticles-regression/ribbon_consumer_additive.ps1']
identities={}
for relative in paths:
    raw=(root/relative).read_bytes();target=out/'source'/relative;target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(raw)
    identities[relative]=hashlib.sha256(raw).hexdigest()
(out/'source-sha256.json').write_text(json.dumps(identities,indent=2)+'\n',encoding='utf-8')
print('Extracted exact additive loop and binder; saved source identities in',out)
