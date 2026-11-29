"""Current-source mixed Ribbon reload boundary, isolated from prior evidence.
NOT full game Reload: INI parsing/assets/game scheduling are outside this adapter.
"""
from pathlib import Path
import hashlib, json, subprocess, time, sys
ROOT=Path(__file__).resolve().parents[2]
from legacy_regression_runtime import output_directory, bytecode_alias
OUT=output_directory(ROOT/'CommunityShaders/build/ALL/ribbon-full-reload-20261113')
OUT.mkdir(parents=True,exist_ok=True)
FEATURES=ROOT/'CommunityShaders/src/Features'
RESULT={'status':'FAIL','scope':'production BuildEmitterData -> PrepareRibbonDraws -> SortRenderGroup -> BindRibbonDraw -> real DrawInstanced; NOT complete game Reload','boundaries':['INI parsing and asset loading excluded; definitions supplied by fixture','production LoadEmitters quota partition extracted unchanged','production CreateParticleBuffer core through freelist/staging extracted; optional clip probes and Cross allocation excluded','production RibbonRuntime and frame lifecycle; AdvanceParticles host scheduler narrowed to fixed births using production BuildEmitterData and Begin/FinishRibbonBirths','draw uses actual VS and stream-output sink, not scene pixel rasterization; production complete Draw not extracted'],'first_failed_phase':None}
def save(): (OUT/'report.json').write_text(json.dumps(RESULT,indent=2)+'\n',encoding='utf-8')
def run(label,args,timeout=60):
    RESULT['phase']=label;save()
    logpath=OUT/(label+'.log')
    if logpath.exists(): logpath.rename(OUT/(label+'.previous-'+str(time.time_ns())+'.log'))
    with logpath.open('wb') as log:
        try: p=subprocess.run([str(x) for x in args],stdout=log,stderr=subprocess.STDOUT,timeout=timeout)
        except subprocess.TimeoutExpired:
            RESULT['first_failed_phase']=label;raise RuntimeError(label+' hard process timeout')
    (OUT/(label+'.exit.json')).write_text(json.dumps({'exit':p.returncode}),encoding='utf-8')
    if p.returncode:
        RESULT['first_failed_phase']=label;raise RuntimeError(label+' exit '+str(p.returncode))
def method(sig):
    a=source.index(sig); b=source.index('\n}\n',a)+3; return source[a:b]
try:
    started=time.monotonic()
    source=(FEATURES/'GPUParticles.cpp').read_text(encoding='utf-8')
    header=(FEATURES/'GPUParticles.h').read_text(encoding='utf-8')
    cpp=(ROOT/'tools/gpuparticles-regression/ribbon_producer_runtime.cpp').read_text(encoding='utf-8')
    # Reuse ONLY the existing adapter construction block; do not import/run its generator.
    generator=(ROOT/'tools/gpuparticles-regression/ribbon_consumer_runtime.py').read_text(encoding='utf-8')
    fragment=generator[generator.index("start=cpp.index(' inline ID3D11DeviceChild*"):generator.index('# Unused producer helper')]
    exec(fragment,globals())
    cpp=cpp[:cpp.index('static std::vector<char> Read(')]
    a=header.index('\tstruct RibbonFlow');b=header.index('\t/** Cross resources',a)
    (OUT/'ribbon_consumer_members.h').write_text(header[a:b],encoding='utf-8')
    compatibility=(FEATURES/'GPUParticlesMeshIntegrationSort.h').read_text(encoding='utf-8')
    (OUT/'legacy_sort_compatibility_under_test.h').write_text(compatibility[compatibility.index('namespace GPUParticlesMesh::Integration'):],encoding='utf-8')
    methods=[method(s) for s in ['bool GPUParticles::PrepareParticleUpdate()','void GPUParticles::EarlyPrepass()','void GPUParticles::EnsureUpdatedForFrame(','bool GPUParticles::QueryFrameState(','void GPUParticles::BuildRenderGroups()','void GPUParticles::CreateSortResources()','void GPUParticles::SortRenderGroup(','GPUParticles::EmitterData GPUParticles::BuildEmitterData(']]
    # Real allocator, excluding diagnostic allocations beyond the three core pools.
    pool=method('void GPUParticles::CreateParticleBuffer()')
    pool=pool[:pool.index('\n\t// Clip probe')]+'''\n bufferCapacity=totalSlots;bufferEmitterCount=emitterCount;particlePoolRebuildPending=false;\n}\n'''
    methods.append(pool)
    quota=source[source.index('\tconst uint32_t capacity = GetParticleCapacity();',source.index('void GPUParticles::LoadEmitters')):source.index('\n\tlogger::info("[GPU Particles] Loaded',source.index('void GPUParticles::LoadEmitters'))]
    methods.append('void GPUParticles::AssignQuotas(){\n'+quota+'\n}\n')
    (OUT/'ribbon_consumer_methods.h').write_text('\n'.join(methods),encoding='utf-8')
    cpp=cpp.replace('namespace eastl {using std::make_unique;using std::unique_ptr;}','namespace eastl {using std::make_unique;using std::unique_ptr;using std::vector;}')
    cpp=cpp.replace('#include <iostream>','#include <iostream>\n#include <cmath>\n#include <d3dcompiler.h>\n#include <thread>')
    cpp=cpp.replace('using float3=GPUParticlesRibbon::Vector;', '''struct float3:GPUParticlesRibbon::Vector {float3(float a,float b,float c){x=a;y=b;z=c;}float3()=default;float3(GPUParticlesRibbon::Vector v){x=v.x;y=v.y;z=v.z;}float Length()const{return std::sqrt(x*x+y*y+z*z);}float3 operator/(float n)const{return {x/n,y/n,z/n};}float3 operator-(const float3& b)const{return {x-b.x,y-b.y,z-b.z};}};
struct float4 {float x=0,y=0,z=0,w=0;float4()=default;float4(float a,float b,float c,float d):x(a),y(b),z(c),w(d){}};
struct uint4 {uint32_t x,y,z,w;uint4(uint32_t a=0,uint32_t b=0,uint32_t c=0,uint32_t d=0):x(a),y(b),z(c),w(d){}};using uint=uint32_t;''')
    cpp=cpp.replace('namespace Util {','namespace Util {inline RE::NiPoint3 GetEyePosition(){return {};}')
    cpp=cpp.replace('T* get()const{return value;}','T* get()const{return value;}explicit operator bool()const{return value!=nullptr;}T* operator->()const{return value;}')
    cpp=cpp.replace('template<class T>struct NiPointer','using NiMatrix3=NiAVObject::Rotation;\n template<class T>struct NiPointer')
    cpp=cpp.replace('namespace logger {','namespace globals::game {struct Cached{struct Point{float x=0,y=0,z=0;};Point GetCameraPosAdjust()const{return {};}};inline Cached frameBufferCached;}\nnamespace logger {template<class...T>void info(T&&...){}')
    extra='''float radius=0,spread=0,spawnRate=2,lifeMin=10,lifeMax=10,softness=0,softenNearFade=0,speedMin=0,speedMax=0,spawnRateDistance=0;float3 direction{0,0,1},gravity{};float sizeKeys[4]{1,1,1,1};float4 colorKeys[4]{{1,1,1,1},{1,1,1,1},{1,1,1,1},{1,1,1,1}};uint32_t maxParticles=4,maxSpawnPerFrame=2,textureIndex=UINT32_MAX;std::string name;struct {float3 halfExtents{1,1,1},scale{1,1,1};float height=1,jitter=0,surfaceBias=1;uint32_t type=0,mode=1,pointCount=0;}shape;'''
    cpp=cpp.replace('RE::NiPointer<RE::NiAVObject> attachNode;',extra+'RE::NiPointer<RE::NiAVObject> attachNode;')
    cpp=cpp.replace('bool Enabled=true,FollowPlayer=false,DepthSort=true;','float Scale=1;uint64_t MeshGpuPeakBytes=UINT64_MAX;bool Enabled=true,FollowPlayer=false,DepthSort=true;')
    a=cpp.index('struct alignas(16) EmitterData');b=cpp.index(' bool CrossReady()',a)
    actual=header[header.index('\tstruct EmitterData'):header.index('\n\tSTATIC_ASSERT_ALIGNAS_16(EmitterData)')]
    cpp=cpp[:a]+actual+'\n EmitterData BuildEmitterData(const EmitterDefinition&,const float3&,uint32_t,uint32_t,uint32_t)const;\n'+cpp[b:]
    cpp=cpp.replace('void CreateParticleBuffer(){bufferEmitterCount=static_cast<uint32_t>(emitters.size());particlePoolRebuildPending=false;}','void CreateParticleBuffer();void AssignQuotas();void CreateCrossResources(){}void InvalidateTransmittance(){}void InvalidateParticleProbes(){}bool crossAvailable=false,crossSnapshotValid=false;static constexpr uint32_t kProbeSlots=24;struct ParticleData{uint32_t words[16];};std::unique_ptr<Buffer> deadCountStaging,particleProbeStaging;uint32_t deadCountStagingCapacity=0;uint32_t GetParticleCapacity()const{return 31;}')
    cpp=cpp.replace('uint32_t ComputeTotalSlots()const{return bufferCapacity;}','uint32_t ComputeTotalSlots()const{uint32_t n=0;for(auto& d:emitters)n+=d.quota;return n;}')
    cpp=cpp.replace('void AdvanceParticles(float){++oldShapeVisits;}','void AdvanceParticles(float);')
    cpp=cpp.replace('void TestLegacySortSizing();','void TestLegacySortSizing(){}void SortRenderGroup(const RenderGroup&);')
    # RenderGroup is declared below the public method declarations.
    cpp=cpp.replace('void SortRenderGroup(const RenderGroup&);','')
    cpp=cpp.replace(' std::vector<RenderGroup> renderGroups;',' void SortRenderGroup(const RenderGroup&);static constexpr uint32_t kSortThreadGroupSize=256;\n std::vector<RenderGroup> renderGroups;')
    cpp += Path(__file__).with_suffix('.cpp').read_text(encoding='utf-8')
    (OUT/'ribbon_full_reload.generated.cpp').write_text(cpp,encoding='utf-8')
    paths=[FEATURES/'GPUParticles.cpp',FEATURES/'GPUParticles.h',*FEATURES.glob('GPUParticlesRibbon*.h'),ROOT/'tools/gpuparticles-regression/ribbon_producer_runtime.cpp',ROOT/'tools/gpuparticles-regression/ribbon_consumer_runtime.py',Path(__file__),Path(__file__).with_suffix('.cpp')]
    shaderroot=ROOT/'CommunityShaders/features/GPUParticles/Shaders'
    paths+=list((shaderroot/'GPUParticles').glob('*.hlsl'))+list((shaderroot/'GPUParticles').glob('*.hlsli'))
    RESULT['source_sha256']={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in paths};save()
    fxc=Path(r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe')
    variants=[(n,'cs_5_0',()) for n in ['SimulateCS','RibbonChainCS','RibbonPrepareCS','RibbonSegmentsCS','RibbonSortBuildCS','SortBuildCS','SortHistogramCS','SortScanCS','SortScatterCS']]
    variants += [('EmitCS','cs_5_0',()),('EmitCS','cs_5_0',('GPUPARTICLES_RIBBON_CHAIN',)),('RibbonChainCS','cs_5_0',('GPUPARTICLES_RIBBON_RESET',))]
    variants += [('RenderVS','vs_5_0',d) for d in [('GPUPARTICLES_RIBBON_RENDER',),('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST'),('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST','GPUPARTICLES_CROSS_BILLBOARD')]]
    variants += [('RenderPS','ps_5_0',defs) for defs in [(),('GPUPARTICLES_RIBBON_RENDER',),('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_CLIP_PROBE')]]
    RESULT['bytecode_sha256']={}
    for index,(name,profile,defs) in enumerate(variants):
        logical=name+'-'+profile+'-'+','.join(defs)+'.dxbc'
        output=OUT/bytecode_alias(logical)
        args=[fxc,'/nologo','/T',profile,'/E','main','/O3','/Ges','/D','WINPC','/D','DX11','/D',{'c':'COMPUTESHADER','v':'VSHADER','p':'PSHADER'}[profile[0]]]
        for d in defs:args+=['/D',d+'=1']
        for inc in [shaderroot,ROOT/'CommunityShaders/package/Shaders',*sorted((ROOT/'CommunityShaders/features').glob('*/Shaders'))]:args+=['/I',inc]
        args+=['/Fo',output,shaderroot/'GPUParticles'/(name+'.hlsl')]
        run('shader-'+str(index)+'-'+name,args,40)
        RESULT['bytecode_sha256'][logical]=hashlib.sha256(output.read_bytes()).hexdigest()
    run('host-compile',['cl.exe','/nologo','/std:c++latest','/EHsc','/W3','/I'+str(OUT),'/I'+str(ROOT/'tools/gpuparticles-regression'),'/I'+str(FEATURES),'/Fo'+str(OUT/'probe.obj'),'/Fe'+str(OUT/'probe.exe'),OUT/'ribbon_full_reload.generated.cpp','/link','d3d11.lib','d3dcompiler.lib'],60)
    for name in ['first-failed-phase.txt','first-pending-phase.txt']:
        path=OUT/name
        if path.exists():path.rename(OUT/(name+'.previous-'+str(time.time_ns())))
    run('runtime',[OUT/'probe.exe',OUT],90)
    RESULT['sources_unchanged']=all(hashlib.sha256((ROOT/p).read_bytes()).hexdigest()==v for p,v in RESULT['source_sha256'].items())
    if not RESULT['sources_unchanged']:
        RESULT['phase']='source-identity';raise RuntimeError('source changed during run')
    RESULT.update(status='PASS',elapsed_seconds=time.monotonic()-started,runtime_summary=(OUT/'runtime.log').read_text(encoding='utf-8').splitlines()[-1])
except Exception as e:
    RESULT['error']=str(e)
    if RESULT.get('phase')=='runtime':
        for name in ['first-failed-phase.txt','first-pending-phase.txt']:
            if (OUT/name).exists():RESULT['first_failed_phase']=(OUT/name).read_text(encoding='utf-8').splitlines()[0];break
    if not RESULT['first_failed_phase']:RESULT['first_failed_phase']=RESULT.get('phase','generation')
finally: save()
print(json.dumps({k:v for k,v in RESULT.items() if not k.endswith('sha256')},indent=2))
sys.exit(0 if RESULT['status']=='PASS' else 1)
