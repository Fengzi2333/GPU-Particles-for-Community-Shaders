import pathlib, sys
root, out = map(pathlib.Path, sys.argv[1:])
source = (root/'CommunityShaders/src/Features/GPUParticles.cpp').read_text(encoding='utf-8-sig')
def section(start,end):
    a=source.index(start); b=source.index(end,a+len(start)); return source[a:b]
control=section('void GPUParticles::EarlyPrepass()', 'bool GPUParticles::QueryFrameState(')
control+=section('void GPUParticles::SynchronizePausedSources()', 'void GPUParticles::AdvanceParticles(')
control+=section('void GPUParticles::Reset()', 'void GPUParticles::ClearShaderCache()')
control+=section('void GPUParticles::LoadEmitters(bool a_reloadAssets)', '// Assets are keyed by path')+'(void)a_reloadAssets; }\n'
advance=section('void GPUParticles::AdvanceParticles(float deltaTime)', 'void GPUParticles::InvalidateTransmittance()')
# Observers immediately after the real native calls; no branch/dispatch arguments changed.
advance=advance.replace('context->Dispatch((spawnCount + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);','context->Dispatch((spawnCount + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1); ++dispatches;')
advance=advance.replace('context->Dispatch((quota + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);','context->Dispatch((quota + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1); ++dispatches;')
control+=advance
control+=section('uint32_t GPUParticles::ComputeSpawnCount(', 'uint32_t GPUParticles::ComputeTotalSlots()')
header=(root/'CommunityShaders/src/Features/GPUParticles.h').read_text(encoding='utf-8-sig')
types=''
for name in ('EmitterData','PerFrameData'):
    a=header.index('struct '+name+'\n');b=header.index('};',a);types+=header[a:b+2]+'\n'
(out/'mesh_lifecycle_contract_types.h').write_text(types,encoding='utf-8')
integration=(root/'CommunityShaders/src/Features/GPUParticlesMeshIntegration.h').read_text(encoding='utf-8-sig')
a=integration.index('void GPUParticles::PrepareMeshFrame()');b=integration.index('bool GPUParticles::PrepareMeshSortPackets()',a)
control+=integration[a:b]
(out/'mesh_lifecycle_contract_control.h').write_text(control,encoding='utf-8')
mutant=control.replace('if (!frameLifecycle.TryBegin(state->frameCount, a_phase))','if ((frameLifecycle.TryBegin(state->frameCount, a_phase), false))')
assert mutant!=control
(out/'mesh_lifecycle_contract_control_negative.h').write_text(mutant,encoding='utf-8')
loader=(root/'CommunityShaders/src/Features/GPUParticlesMeshLoader.cpp').read_text(encoding='utf-8-sig')
a=loader.index('\t\t\tif (entry.request.mesh.flipV) for (auto& vertex : data.vertices)')
b=loader.index('\t\t\tauto bytes = StorageBytes(*normalized',a)
body=loader[a:b]
wrapper='inline GPUParticlesMesh::Asset::Result<GPUParticlesMesh::Asset::Data> ContractFinish(GPUParticlesMesh::Asset::Data data, bool flip) {\nusing namespace GPUParticlesMesh::Asset; struct {struct {struct {bool flipV;}mesh;}request;}entry{{{flip}}}; bool uvChanged=false; GPUParticlesMesh::Asset::Limits core;\n'
(out/'mesh_lifecycle_contract_finish.h').write_text(wrapper+body+'return normalized;\n}\n',encoding='utf-8')
runtime=(root/'tools/gpuparticles-regression/mesh_simulation_runtime_probe.cpp').read_text(encoding='utf-8-sig')
runtime=runtime.replace('int main(int argc,char** argv)', 'int MeshRuntimeOriginalEntry(int argc,char** argv)')
runtime=runtime.replace('"mesh_emit_sim_probe.cpp"', '"'+(root/'tools/gpuparticles-regression/mesh_emit_sim_probe.cpp').as_posix()+'"')
runtime=runtime.replace('"../../CommunityShaders/src/Features/GPUParticlesMeshSimulation.h"', '"'+(root/'CommunityShaders/src/Features/GPUParticlesMeshSimulation.h').as_posix()+'"')
(out/'mesh_lifecycle_contract_runtime_original.h').write_text(runtime,encoding='utf-8')
print('CONTROL_EXTRACT=exact contiguous Early/Ensure, SynchronizePausedSources, Reset, Advance, ComputeSpawnCount/UpdateBurst and Integration PrepareMeshFrame/MeshReady; observers added only immediately after two unchanged Dispatch calls; no scheduler rewrite')
print('FINISH_EXTRACT=exact FlipV/tangent/Normalize block only; material replacement/pinning/budget publication excluded')
