from pathlib import Path
import hashlib,json,re
ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'CommunityShaders/build/ALL/ribbon-20261111/worker'
production=[
 'CommunityShaders/src/Features/GPUParticles.h',
 'CommunityShaders/src/Features/GPUParticles.cpp',
 'CommunityShaders/src/Features/GPUParticlesRibbon.h',
 'CommunityShaders/src/Features/GPUParticlesRibbonRuntime.h',
 'CommunityShaders/src/Features/GPUParticlesRibbonBindings.h',
 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl',
 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/Ribbon.hlsli',
 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonChainCS.hlsl',
 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonPrepareCS.hlsl',
 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonSegmentsCS.hlsl',
 'docs/design/ribbon.md']
tests=['ribbon_config_probe.cpp','run_ribbon_config_probe.ps1','ribbon_producer_gpu.py','ribbon_producer_kernels.py','ribbon_producer_bindings.cpp','ribbon_producer_bindings.ps1','ribbon_producer_runtime.cpp','ribbon_producer_runtime.ps1','ribbon_producer_manifest.py']
files=production+['tools/gpuparticles-regression/'+p for p in tests]
def text(path):
 b=path.read_bytes()
 return b.decode('utf-16') if b.startswith((b'\xff\xfe',b'\xfe\xff')) else b.decode('utf-8-sig',errors='replace')
sha={}
for name in files:
 p=ROOT/name;b=p.read_bytes();sha[name]=hashlib.sha256(b).hexdigest()
 dest=OUT/'source-final'/name;dest.parent.mkdir(parents=True,exist_ok=True);dest.write_bytes(b)
 assert not any(line.rstrip()!=line for line in b.decode('utf-8').splitlines()),name+' trailing whitespace'
 if name in [production[0],production[1],production[5]]:
  baseline=OUT.parent/'baseline'/name
  old=baseline.read_bytes()
  assert (old.count(b'\r\n')==old.count(b'\n'))==(b.count(b'\r\n')==b.count(b'\n')),name+' EOL changed'
for name,expected in [('config-final.run.log','PASS assertions=37'),('producer-runtime.run.log','assertions=20'),('producer-bindings.run.log','DEBUG_LAYER=ON')]:
 assert expected in text(OUT/name),(name,expected)
kernels=json.loads((OUT/'producer-kernels.json').read_text(encoding='utf-8'))
emit=json.loads((OUT/'emit-green.json').read_text(encoding='utf-8'))
assert kernels['status']=='PASS' and emit['status']=='PASS'
for name,source_sha in kernels['source_sha256'].items():
 assert sha['CommunityShaders/features/GPUParticles/Shaders/GPUParticles/'+name]==source_sha,name+' stale kernel result'
assert emit['source_sha256']==sha[production[5]],'stale Emit result'
shader_diagnostics={name:re.findall(r'warning [A-Z][0-9]+',text(OUT/(name+'.compile.log'))) for name in ['emit-green','chain','chain-reset','prepare','segments']}
assert not any(shader_diagnostics[name] for name in ['chain','chain-reset','prepare','segments']),shader_diagnostics
ac={
 'AC-1':{'status':'partial_targeted_pass','covered':['unordered freelist receipts','logical request identity','failed births break','dense3 endpoint layout'],'parent_independent_remaining':['two workgroups','concurrent streams','full runtime chain dispatch integration']},
 'AC-2':{'status':'targeted_pass','covered':['middle death','immediate next-frame slot reuse','new sequence','old hole remains disconnected']},
 'AC-3':{'status':'targeted_pass','covered':['time/distance OR','dt partition','temporary head','stationary','small dt double clock','history restart after full expiry']},
 'AC-4':{'status':'targeted_pass_engine_boundary_stubbed','covered':['teleport','candidate gap','missing node','node rebind/recovery','explicit resource invalidation','stream generation quarantine'],'remaining':['real engine object lifetime/game test']},
 'AC-5':{'status':'targeted_pass','covered':['extracted actual Early/Prepare/Query','history-only no main pool','repeat Early/Late','pause/resume','failed common Early no Late retry','private allocation/Map/shader isolation']},
 'AC-6':{'status':'targeted_pass','covered':['history ring overwrite','bounded samples','N/D budgets','wide overflow rejection','fixed invalid segment entries','subdivision overflow counter']},
 'AC-7':{'status':'producer_partial_pass_geometry_deferred_task3','covered':['persistent 180-degree break both sources','finite prepared tangent','zero unused entries'],'deferred':['actual VS shared join','Facing degeneration','vertex continuity']},
 'AC-8':{'status':'producer_partial_pass_uv_deferred_task3','covered':['dynamic current world arc','tail eviction retains phase','robust compensated arc helper','age/current normalized length fields'],'deferred':['actual Tile UV wrap derivatives','VS width/color interpolation']}}
result={'status':'TASK2_IMPLEMENTED_TARGETED_GREEN_PARENT_BUILD_REVIEW_PENDING','sources_sha256':sha,'source_snapshot':'source-final/','commands':[
 'python -B tools/gpuparticles-regression/ribbon_producer_gpu.py emit-green',
 'python -B tools/gpuparticles-regression/ribbon_producer_kernels.py',
 'tools/gpuparticles-regression/run_ribbon_config_probe.ps1 -Label config-final',
 'tools/gpuparticles-regression/ribbon_producer_runtime.ps1',
 'tools/gpuparticles-regression/ribbon_producer_bindings.ps1'],
 'results':{'emit_receipt_assertions':4,'cpu_assertions':37,'actual_runtime_assertions':20,'actual_binding_assertions':10,'binding_debug_layer':'ON','binding_debug_errors':0,'compiled_connection_mutant_rejected':True,'gpu_kernel_results':kernels},
 'red_evidence':['emit-red.json','config-red-mutant.run.log','candidate-gap-red.run.log','reverse-red.run.log','empty-history-red.run.log','underflow-red.run.log','producer-kernels-failure-*.log','chain-count-quarantine.*','chain-reverse.*','arc-helper-e1d05776f5a6.*'],
 'shader_current_diagnostics':shader_diagnostics,'AC_1_to_8':ac,
 'flags':{'source':{'SourceHistory':0,'ParticleChain':1},'publication_valid_bit':0,'dense_bits':[2,19],'reserved_must_be_zero_mask':'0xFFF00002','stream_view_index':0,'prepare_stream_srv_slot':3},
 'budget_revision':{'gpu_layouts_unchanged':[64,304,272,192],'cpu_history_bytes_per_capacity_entry':72,'cpu_birth_timestamp_bytes_per_entry':8,'sort_output_reserved_bytes_per_ribbon':16},
 'not_run':['full production C++ build (parent-owned)','full FXC gate (parent-owned)','prepare/package (parent-owned)','parent independent GPU regressions','game/VR/performance'],
 'limitations':['runtime fixture executes extracted actual Early/Prepare/Query and entire RibbonRuntime, but old particle advance/engine source APIs are narrow boundary stubs','kernel initial connection mutant was executed after first implementation GREEN; later count/reversal/arc and CPU corrections have observed pre-fix behavioral RED','first toolchain/PowerShell/HLSL syntax iterations were visible terminal failures; exact initial compiler transcript was not separately archived before labeled snapshots were introduced']}
(OUT/'producer-tests.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
print('PASS manifest source files=',len(sha),'new kernel diagnostics=0; Emit CHAIN warnings=',shader_diagnostics['emit-green'],'; baseline production EOL preserved')
