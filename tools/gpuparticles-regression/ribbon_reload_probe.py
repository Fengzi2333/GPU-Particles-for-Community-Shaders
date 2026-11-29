"""Narrow reuse of producer fixture; all generated artifacts stay in new evidence directory."""
from pathlib import Path
import hashlib,json,subprocess,sys,time
ROOT=Path(__file__).resolve().parents[2]
from legacy_regression_runtime import output_directory
OUT=output_directory(ROOT/'CommunityShaders/build/ALL/ribbon-reload-20261113')
FEATURES=ROOT/'CommunityShaders/src/Features'
OUT.mkdir(parents=True,exist_ok=True)
RESULT={'status':'FAIL','scope':'WARP production RibbonRuntime + extracted Early/Prepare/Query; NOT full LoadEmitters','existing_dxbc_reused':False,
        'real_calls':['PrepareParticleUpdate','EarlyPrepass','EnsureUpdatedForFrame','QueryFrameState','all GPUParticlesRibbonRuntime.h methods','D3D11 WARP DEBUG','current Emit/Simulate/Chain/Reset/Prepare/Segments bytecode'],
        'adapter_boundaries':['LoadEmitters/CreateParticleBuffer remain stubs; definitions and pool rebuilt manually','AdvanceParticles replaced by fixed 2-birth kernel submission, not production scheduler/BuildEmitterData','BuildRenderGroups/Cross/physical/transmittance/attachment/game/UI remain existing fixture stubs','No full INI/assets/UI/game reload, draw/consumer preparation, or multi-thread interaction','Alias scan tests no retired resource remains bound from initially empty D3D state; not deliberately seeded stale views']}
def save():
    (OUT/'report.json').write_text(json.dumps(RESULT,indent=2)+'\n',encoding='utf-8')
def run(label,args,timeout):
    RESULT['phase']=label;save()
    with (OUT/(label+'.log')).open('wb') as log:
        try:
            p=subprocess.run([str(a) for a in args],stdout=log,stderr=subprocess.STDOUT,timeout=timeout)
            code=p.returncode
        except subprocess.TimeoutExpired:
            (OUT/(label+'.exit.json')).write_text(json.dumps({'timeout':True,'timeout_seconds':timeout,'exit':124}),encoding='utf-8')
            raise RuntimeError(label+' hard timeout')
    (OUT/(label+'.exit.json')).write_text(json.dumps({'timeout':False,'exit':code}),encoding='utf-8')
    if code:raise RuntimeError(label+' exit '+str(code))
try:
    started=time.monotonic()
    header=(FEATURES/'GPUParticles.h').read_text(encoding='utf-8')
    source=(FEATURES/'GPUParticles.cpp').read_text(encoding='utf-8')
    base=(ROOT/'tools/gpuparticles-regression/ribbon_producer_runtime.cpp').read_text(encoding='utf-8')
    paths=[FEATURES/'GPUParticles.cpp',FEATURES/'GPUParticles.h',*FEATURES.glob('GPUParticlesRibbon*.h'),FEATURES/'GPUParticlesFrameLifecycle.h',FEATURES/'GPUParticlesUpdateBindings.h',ROOT/'tools/gpuparticles-regression/ribbon_producer_runtime.cpp',Path(__file__),Path(__file__).with_suffix('.cpp')]
    shaders=ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles'
    paths += [shaders/n for n in ['EmitCS.hlsl','SimulateCS.hlsl','RibbonChainCS.hlsl','RibbonPrepareCS.hlsl','RibbonSegmentsCS.hlsl','Ribbon.hlsli','GPUParticles.hlsli']]
    paths += [ROOT/'CommunityShaders/package/Shaders/Common/Random.hlsli']
    hashes={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}
    RESULT['source_sha256']=hashes;save()
    begin=header.index('\tstruct RibbonFlow');end=header.index('\t/** Cross resources',begin)
    (OUT/'ribbon_producer_members.h').write_text(header[begin:end],encoding='utf-8')
    methods=[]
    for signature in ['bool GPUParticles::PrepareParticleUpdate()','void GPUParticles::EarlyPrepass()','void GPUParticles::EnsureUpdatedForFrame(','bool GPUParticles::QueryFrameState(']:
        begin=source.index(signature);end=source.index('\n}\n',begin)+3;methods.append(source[begin:end])
    (OUT/'ribbon_producer_early.h').write_text('\n'.join(methods),encoding='utf-8')
    base=base[:base.index('int main(')]
    base=base.replace('void AdvanceParticles(float){++oldShapeVisits;}','void AdvanceParticles(float);')
    base=base.replace('ConstantBufferDesc<GPUParticlesRibbon::EmitterData>()','ConstantBufferDesc<std::array<uint32_t,76>>()')
    begin=base.index('  ++shaderCompilations;if(shaderFailure)return nullptr;');end=base.index('\n  std::ifstream input',begin)
    base=base[:begin]+'''  ++shaderCompilations;if(shaderFailure)return nullptr;std::wstring name(path);std::string file=name.find(L"SimulateCS")!=name.npos?"simulate":name.find(L"EmitCS")!=name.npos?"emit-green":name.find(L"RibbonPrepare")!=name.npos?"prepare":name.find(L"RibbonSegments")!=name.npos?"segments":defines.empty()?"chain":"chain-reset";'''+base[end:]
    # Producer helper for its old main is unused in this independent entry.
    begin=base.index('static void InitOldBoundary(');base=base[:begin]
    base += Path(__file__).with_suffix('.cpp').read_text(encoding='utf-8')
    (OUT/'ribbon_reload_probe.generated.cpp').write_text(base,encoding='utf-8')
    fxc=Path(r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe')
    variants=[('emit-green','EmitCS.hlsl',['GPUPARTICLES_RIBBON_CHAIN=1']),('simulate','SimulateCS.hlsl',[]),('chain','RibbonChainCS.hlsl',[]),('chain-reset','RibbonChainCS.hlsl',['GPUPARTICLES_RIBBON_RESET=1']),('prepare','RibbonPrepareCS.hlsl',[]),('segments','RibbonSegmentsCS.hlsl',[])]
    for label,name,defines in variants:
        args=[fxc,'/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/D','WINPC','/D','DX11','/D','COMPUTESHADER']
        for define in defines:args += ['/D',define]
        args += ['/I',shaders.parent,'/I',ROOT/'CommunityShaders/package/Shaders','/Fo',OUT/(label+'.dxbc'),shaders/name]
        run(label+'-compile',args,35)
    run('host-compile',['cl.exe','/nologo','/std:c++latest','/EHsc','/W4','/WX','/I'+str(OUT),'/I'+str(ROOT/'tools/gpuparticles-regression'),'/I'+str(FEATURES),'/Fo'+str(OUT/'probe.obj'),'/Fe'+str(OUT/'probe.exe'),OUT/'ribbon_reload_probe.generated.cpp','/link','d3d11.lib'],45)
    run('runtime',[OUT/'probe.exe',OUT],45)
    RESULT['runtime_summary']=(OUT/'runtime.log').read_text(encoding='utf-8').splitlines()[-1]
    RESULT['sources_unchanged']=all(hashlib.sha256((ROOT/p).read_bytes()).hexdigest()==sha for p,sha in hashes.items())
    if not RESULT['sources_unchanged']:raise RuntimeError('source changed during run; rerun required')
    RESULT.update(status='PASS',conclusion='No hang reproduced inside tested boundary; full LoadEmitters/UI/assets not tested',elapsed_seconds=time.monotonic()-started)
except Exception as error:
    RESULT['error']=str(error)
finally:
    save()
print(json.dumps({k:v for k,v in RESULT.items() if k!='source_sha256'},indent=2))
sys.exit(0 if RESULT['status']=='PASS' else 1)
