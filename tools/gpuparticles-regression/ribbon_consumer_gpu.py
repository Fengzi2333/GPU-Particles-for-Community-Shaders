"""Worker-owned real production Ribbon VS tests; parent tools are read-only."""
from pathlib import Path
import sys, os, json, hashlib, time
os.environ['GPUPARTICLES_RUNTIME_CHECK']='1'
ROOT=Path(__file__).resolve().parents[2]
EVIDENCE=ROOT/'CommunityShaders/build/ALL/ribbon-20261111'
sys.path.insert(0,str(EVIDENCE))
import gpu_validation as g
import ribbon_render_gpu as cases
OUT=EVIDENCE/'consumer'
OUT.mkdir(exist_ok=True)
# Preserve baseline lookup while keeping all newly generated evidence worker-owned.
original_compile=g.compile_shader
def compile_owned(label,relative,profile,defines=(),baseline=False,extra_include=None):
    if baseline:
        relative=str(EVIDENCE/'baseline'/relative)
    import time
    label=label+'-'+str(time.time_ns())
    snapshot=OUT/'source-snapshots'/label;snapshot.mkdir(parents=True,exist_ok=True)
    source=ROOT/relative
    if source.is_file():(snapshot/'entry.hlsl').write_bytes(source.read_bytes())
    for dependency in ['Ribbon.hlsli','RibbonRender.hlsli','MaterialInputs.hlsli']:
        path=ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles'/dependency
        if extra_include and (Path(extra_include)/'GPUParticles'/dependency).is_file():path=Path(extra_include)/'GPUParticles'/dependency
        if path.is_file():(snapshot/dependency).write_bytes(path.read_bytes())
    return original_compile(label,relative,profile,defines,False,extra_include)
g.OUT=OUT
g.compile_shader=compile_owned
original_execute=g.execute
def execute_owned(label,*args,**kwargs):
    import time
    return original_execute(label+'-'+str(time.time_ns()),*args,**kwargs)
g.execute=execute_owned
if __name__=='__main__':
    red='--red' in sys.argv
    binary=g.compile_shader('consumer-vs-red' if red else 'consumer-vs',cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER=1','GPUPARTICLES_SORTED_LIST=1'),red)
    result={'mode':'runtime O3/Ges/WINPC/DX11/VSHADER','baseline':red,'bytecode_sha256':hashlib.sha256(binary.read_bytes()).hexdigest()}
    try:
        cases.basic_case(binary,'consumer-basic-red' if red else 'consumer-basic')
        if red: raise RuntimeError('baseline unexpectedly accepted tagged segment')
        cases.basic_case(binary,'consumer-no-main',omit_main=True)
        cases.basic_case(binary,'consumer-resource-high-valid',active_resource=2**32+7,resource=2**32+7)
        cases.basic_case(binary,'consumer-resource-high-stale',active_resource=2**32+7,resource=7)
        a=cases.basic_case(binary,'consumer-sub0',subdivision=0,count=2)
        b=cases.basic_case(binary,'consumer-sub1',subdivision=1,count=2)
        cases.check(all(cases.p.close(x['TEXCOORD2'],y['TEXCOORD2']) for x,y in zip(a[2:],b[:2])),'subdivision shared edges')
        cases.basic_case(binary,'consumer-camera',camera=(3.,-7.,11.))
        cases.basic_case(binary,'consumer-planes',planes=5)
        cases.basic_case(binary,'consumer-tile-cross',uv_mode=1,repeat_length=4.,arc_start=3.75)
        cases.basic_case(binary,'consumer-tile-compensated',uv_mode=1,repeat_length=4.,arc_start=2.**40+.25)
        cases.basic_case(binary,'consumer-tile-non-power-period',uv_mode=1,repeat_length=7.,arc_start=2.**40+.25)
        cases.basic_case(binary,'consumer-tile-negative-low-part',uv_mode=1,repeat_length=7.,arc_start=2.**40-.25)
        cases.basic_case(binary,'consumer-tile-fractional-period',uv_mode=1,repeat_length=.375,arc_start=2.**40+.25)
        result.update(status='PASS',checks=cases.CHECKS)
    except AssertionError as error:
        result.update(status='RED_CONFIRMED' if red else 'FAIL',failure=str(error),checks=cases.CHECKS)
        if not red: raise
        assert 'tagged segment' in str(error),str(error)
    finally:
        payload=json.dumps(result,indent=2)+'\n'
        (OUT/('geometry-result-'+str(time.time_ns())+'.json')).write_text(payload,encoding='utf-8')
        (OUT/('geometry-red.json' if red else 'geometry.json')).write_text(payload,encoding='utf-8')
    print(result['status'],len(cases.CHECKS),result.get('failure',''))
