from pathlib import Path
import sys
root,out=map(Path,sys.argv[1:])
def read(p):return (root/p).read_text(encoding='utf-8-sig')
def between(s,a,b):
 start=s.index(a);return s[start:s.index(b,start+len(a))]
s=read('CommunityShaders/src/Features/GPUParticles.cpp')
i=read('CommunityShaders/src/Features/GPUParticlesMeshIntegration.h')
h=read('CommunityShaders/src/Features/GPUParticles.h')
control=between(s,'void GPUParticles::LoadEmitters(bool a_reloadAssets)','std::string GPUParticles::NormalizeAssetPath(')
control+=between(i,'void GPUParticles::QueueMeshAssets()','void GPUParticles::PrepareMeshFrame()')
# Only the engine resource-provider factory is bound to an offline binary stream.
# All Queue/Loader/Atlas/budget/retirement control and assertions remain production code.
factory='GPUParticlesMesh::Resources::CreateEngineProvider()'
assert control.count(factory)==1
control=control.replace(factory,'ContractResourceProvider()')
(out/'mesh_transaction_contract_control.h').write_text(control,encoding='utf-8')
# Exact complete Mesh and named-material branch, including source precedence/path validation.
body=between(s,'\tconst std::string renderMode = GetIniString(ini, "Emitter", "RenderMode", "Billboard");','\tif (parsed.renderMode == RenderMode::Ribbon) {')
(out/'mesh_transaction_contract_ini.h').write_text(body,encoding='utf-8')
types=between(h,'\tstruct EmitterData\n','\tstruct PerFrameData\n')
# Stop after the real EmitterData closing declaration; following assert is host-specific.
types=types[:types.index('};')+2]
(out/'mesh_transaction_contract_types.h').write_text(types,encoding='utf-8')
runtime=read('CommunityShaders/src/Features/GPUParticlesMeshMainRuntime.h')
mutant=runtime.replace('return bytes;', 'return bytes + 16; // Negative control: corrupt the actual resource ledger.', 1)
assert mutant!=runtime
(out/'mesh_transaction_contract_runtime_negative.h').write_text(mutant,encoding='utf-8')
print('EXTRACT=complete LoadEmitters, QueueMeshAssets, PrepareMeshResources; only engine-provider factory bound to fixture BinaryStream through production EngineProvider; complete RenderMode/Mesh INI branch; actual MainRuntime direct include; compiled numeric ledger negative artifact')
