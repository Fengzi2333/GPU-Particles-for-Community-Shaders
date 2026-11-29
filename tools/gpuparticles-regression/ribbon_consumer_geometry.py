"""Additional worker-owned geometry and compilable consumer-mutant behavior probes."""
import ribbon_consumer_gpu as h
import math,json
p=h.cases.p;g=h.g
checks=[]
def check(ok,name):
    assert ok,name
    checks.append(name)
def run():
    binary=g.compile_shader('consumer-geometry-expanded',h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST'))
    def execute(label,points,segments,config,material=None,main=None,draw=None,instances=1):
        return g.execute(label,binary,1,srvs=[(0,64,main or g.particle()),(1,4,g.u4([0x80000000+i for i in range(len(segments)//16)])),(2,272,material or g.render_data(size=2)),(6,64,points),(7,16,segments),(8,192,bytes(config))],cbs=[(1,0,g.frame()),(3,0,draw or h.cases.ribbon_draw(entries=len(segments)//16))],instances=instances)
    config=bytearray(p.configuration(source=0,capacity=3,spawn=0));g.putu(config,4,1);g.putf(config,96,0,0,1)
    tangent=(2**-.5,2**-.5,0.)
    points=p.endpoint((-1.,0.,10.),tangent=(1.,0.,0.),next_slot=1)+p.endpoint((0.,0.,10.),tangent=tangent,previous=0,next_slot=2,connected=1)+p.endpoint((0.,1.,10.),tangent=(0.,1.,0.),previous=1,connected=1)
    segments=g.u4([0,1,0,1,1,2,0,1])
    records=execute('consumer-shared-turn',points,segments,config,instances=2)
    check(all(p.close(a['TEXCOORD2'],b['TEXCOORD2']) for a,b in zip(records[2:4],records[4:6])),'neighbor segments share original turn edges')
    check(all(math.isfinite(v) for r in records for values in r.values() for v in values),'turn miter finite')
    config=bytearray(p.configuration(source=0,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,1,0,0)
    points=p.endpoint((0.,0.,10.),tangent=(0.,0.,1.),next_slot=1,twist=math.pi/2)+p.endpoint((0.,0.,14.),tangent=(0.,0.,1.),previous=0,connected=1,twist=math.pi/2)
    records=execute('consumer-twist',points,g.u4([0,1,0,1]),config)
    check(abs(records[1]['TEXCOORD2'][1]-records[0]['TEXCOORD2'][1]-2)<1e-5,'twist rotates full-width edge about tangent')
    g.putu(config,4,2);g.putf(config,112,0,0,math.sin(math.pi/4),math.cos(math.pi/4))
    points=p.endpoint((0.,0.,10.),tangent=(0.,0.,1.),next_slot=1)+p.endpoint((0.,0.,14.),tangent=(0.,0.,1.),previous=0,connected=1)
    records=execute('consumer-full-quaternion',points,g.u4([0,1,0,1]),config)
    check(abs(records[1]['TEXCOORD2'][1]-records[0]['TEXCOORD2'][1]-2)<1e-5,'Emitter facing applies full quaternion')
    g.putu(config,4,0)
    records=execute('consumer-camera-parallel',points,g.u4([0,1,0,1]),config)
    check(all(math.isfinite(v) for r in records for values in r.values() for v in values),'camera parallel uses finite deterministic orthogonal fallback')
    config=bytearray(p.configuration(source=1,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,1,0,0)
    main=bytearray(g.particle((0.,0.,10.),size=3)+g.particle((0.,0.,14.),size=3));g.putf(main,36,.25,.5,.75);g.putf(main,100,.25,.5,.75)
    records=execute('consumer-chain-multipliers',points,g.u4([0,1,0,1]),config,main=main)
    check(abs(records[1]['TEXCOORD2'][0]-records[0]['TEXCOORD2'][0]-6)<1e-5,'ParticleChain retains actual main-slot size multiplier')
    check(all(p.close(r['COLOR0'][:3],(.25,.5,.75)) for r in records),'ParticleChain retains actual main-slot RGB multipliers')
    # Independent width and color drivers, with authored four-key curves.
    material=bytearray(g.render_data())
    for i in range(4):g.putf(material,i*16,1+i,0,0,0);g.putf(material,64+i*16,i/3,1,1,1)
    config=bytearray(p.configuration(source=0,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,1,0,0);g.putu(config,8,1,0)
    points=p.endpoint((0.,0.,10.),age=.25,tangent=(0.,0.,1.),length=0,next_slot=1)+p.endpoint((0.,0.,14.),age=.25,tangent=(0.,0.,1.),length=1,previous=0,connected=1)
    records=execute('consumer-independent-drivers',points,g.u4([0,1,0,1]),config,material=bytes(material))
    check(abs(records[3]['TEXCOORD2'][0]-records[2]['TEXCOORD2'][0]-4)<1e-5,'Width Length driver uses current component fraction')
    check(all(abs(r['COLOR0'][0]-.25)<1e-5 for r in records),'Color Age driver independent from width Length')
    draw=bytearray(h.cases.ribbon_draw());g.putu(draw,24,1)
    records=execute('consumer-stale-main-high',points,g.u4([0,1,0,1]),config,draw=bytes(draw))
    check(all(r['COLOR0']==(0,0,0,0) for r in records),'full main-generation high word rejects stale draw')
    invalid_config=bytearray(config);g.putf(invalid_config,88,0);g.putu(invalid_config,108,1)
    invalid_records=execute('consumer-invalid-repeat-length',points,g.u4([0,1,0,1]),invalid_config)
    check(all(r['COLOR0']==(0,0,0,0) for r in invalid_records),'invalid repeat length is rejected before emitting NaN UV')
    import cross_gpu_cases as cross
    mixed=g.compile_shader('consumer-three-shape-vs',h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST','GPUPARTICLES_CROSS_BILLBOARD'))
    config=bytearray(p.configuration(source=0,capacity=2,emitter_index=2,spawn=0));g.putu(config,4,1);g.putf(config,96,0,1,0);g.putu(config,108,1)
    points=p.endpoint((10.,20.,30.),tangent=(1.,0.,0.),next_slot=1)+p.endpoint((14.,20.,30.),tangent=(1.,0.,0.),previous=0,connected=1)
    records=g.execute('consumer-three-shape-mixed',mixed,1,srvs=[(0,64,g.particle((2.,0.,10.),emitter=0)+g.particle((4.,0.,10.),emitter=1)),(1,4,g.u4([1,0x80000000,0])),(2,272,g.render_data(index=0)+g.render_data(index=1)+g.render_data(index=2)),(4,128,cross.geometry(source=0xFFFFFFFF,planes=0,index=0)+cross.geometry(planes=2,slot=1,index=1)),(5,32,cross.state()),(6,64,points),(7,16,g.u4([0,1,0,1])),(8,192,bytes(config))],cbs=[(1,0,g.frame()),(2,0,g.u4([3,3,9,0])),(3,0,h.cases.ribbon_draw(entries=3,planes=3))],instances=9)
    for entry,identity in enumerate([1,2,0]):
        for plane in range(3):
            quad=records[(entry*3+plane)*4:(entry*3+plane+1)*4]
            if plane >= (2 if entry==0 else 1):check(all(r['COLOR0']==(0,0,0,0) for r in quad),f'mixed shape {entry} plane {plane} empty')
            else:
                check(all(r['TEXCOORD5']==(identity,) for r in quad),f'mixed typed reference {entry} plane {plane} identity')
                check(all(r['TEXCOORD8']==(1 if entry==1 else 0,) for r in quad),f'mixed shape {entry} plane {plane} chooses Ribbon wrap only for Tile Ribbon')
    additive=g.compile_shader('consumer-additive-vs',h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER',))
    config=bytearray(p.configuration(source=0,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,0,1,0)
    records=g.execute('consumer-additive-no-main',additive,1,srvs=[(6,64,points),(7,16,g.u4([0,1,0,1])),(8,192,bytes(config))],cbs=[(0,0,g.emitter(size=2,quota=0)),(1,0,g.frame()),(3,0,h.cases.ribbon_draw())])
    check(abs(records[1]['TEXCOORD2'][1]-records[0]['TEXCOORD2'][1]-2)<1e-5,'additive SourceHistory uses actual legacy 304B curves without main pool')
    check(all(r['TEXCOORD5']==(0,) for r in records),'additive Ribbon keeps original emitter material identity')
    mutants=[]
    original=(h.ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonRender.hlsli').read_text(encoding='utf-8')
    for name,old,new in [('generation','!all(config.generation.zw==RibbonDraw.zw)','false'),('tile','u=(phase+delta*t)/config.geometry.z;','u=0;')]:
        folder=h.OUT/('mutant-'+name);(folder/'GPUParticles').mkdir(parents=True,exist_ok=True)
        assert old in original
        (folder/'GPUParticles/RibbonRender.hlsli').write_text(original.replace(old,new),encoding='utf-8')
        shader=g.compile_shader('consumer-mutant-'+name,h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST'),extra_include=folder)
        try:
            if name=='generation':h.cases.basic_case(shader,'consumer-mutant-generation',active_resource=2**32+7,resource=7)
            else:h.cases.basic_case(shader,'consumer-mutant-tile',uv_mode=1,repeat_length=4,arc_start=3.75)
        except AssertionError as error:mutants.append({'name':name,'compiled':True,'executed':True,'rejected':str(error)})
        else:raise AssertionError('compilable mutant survived '+name)
    (h.OUT/'geometry-expanded.json').write_text(json.dumps({'status':'PASS','checks':checks,'mutants':mutants},indent=2)+'\n',encoding='utf-8')
    print('PASS',len(checks),'expanded geometry checks;',len(mutants),'compiled mutants rejected')
if __name__=='__main__':run()
