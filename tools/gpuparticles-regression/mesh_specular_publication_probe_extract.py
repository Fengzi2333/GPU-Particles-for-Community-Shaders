import pathlib, sys, hashlib, json
root, out = map(pathlib.Path, sys.argv[1:])
source = root / 'CommunityShaders/src/Features/DynamicCubemaps.cpp'
old = root / 'CommunityShaders/build/ALL/mesh-20261114/specular-publication01/freeze01/DynamicCubemaps.cpp'
header = root / 'CommunityShaders/src/Features/DynamicCubemaps.h'

def block(text, marker):
    start = text.index(marker)
    opening = text.index('{', start)
    # These selected production bodies contain no brace characters inside literals.
    depth = 0
    for i in range(opening, len(text)):
        if text[i] == '{': depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0: return text[start:i+1]
    raise RuntimeError(marker)

text, baseline = source.read_text(encoding='utf-8-sig'), old.read_text(encoding='utf-8-sig')
methods = ['void DynamicCubemaps::Irradiance(', 'void DynamicCubemaps::CompressToBC6H(']
def renamed(body, name):
    declaration, rest = body.split('{', 1)
    return declaration.replace('DynamicCubemaps::', name+'::') + '{' + rest
observed = [renamed(block(text, m), 'ObservedCube') for m in methods]
legacy = [renamed(block(baseline, m), 'LegacyCube') for m in methods]
helpers = [block(text,m) for m in ['static bool SpecularTextureDescription(', 'static bool SpecularUavMatches(', 'static bool SpecularSrvMatches(']]
helpers += [renamed(block(text,m), 'ObservedCube') for m in ['DynamicCubemapSpecular::Identity DynamicCubemaps::SpecularIdentity(', 'bool DynamicCubemaps::ObserveSpecularDevice()', 'DynamicCubemaps::SpecularInputs DynamicCubemaps::GetParticleSpecularResources()']]
epoch = block(header.read_text(encoding='utf-8-sig'), 'struct DynamicCubemapSourceEpoch') + ';'
(out/'epoch.inc').write_text(epoch,encoding='utf-8')
(out/'observed.inc').write_text('\n\n'.join(helpers+observed),encoding='utf-8')
(out/'legacy.inc').write_text('\n\n'.join(legacy),encoding='utf-8')
# Preserve the existing task call graph, reset/recompile scheduling, and legacy binder byte-for-byte.
protected = ['void DynamicCubemaps::UpdateCubemap()', 'void DynamicCubemaps::PostDeferred()', 'void DynamicCubemaps::ClearShaderCache()']
for marker in protected:
    if block(text, marker) != block(baseline, marker): raise RuntimeError('Unrelated scheduling/binder/cache body changed: '+marker)
if text.count('environmentSourceEpoch.Invalidate();') != baseline.count('environmentSourceEpoch.Invalidate();'):
    raise RuntimeError('An existing source invalidation site changed')
# Retain immutable source inputs, including complete producer sources, not only extracted statements.
paths=[source,header,old,root/'CommunityShaders/src/Features/DynamicCubemapSpecularPublication.h',root/'CommunityShaders/src/Features/GPUParticlesMeshLightingSources.h',root/'CommunityShaders/src/Features/GPUParticlesMeshLightingSources.cpp',pathlib.Path(__file__),root/'tools/gpuparticles-regression/mesh_specular_publication_probe.cpp']
snapshot=out/'sources';snapshot.mkdir()
manifest=[]
for p in paths:
    data=p.read_bytes();(snapshot/('baseline-'+p.name if p==old else p.name)).write_bytes(data);manifest.append({'source':str(p),'sha256':hashlib.sha256(data).hexdigest()})
(out/'source_sha256.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
# A compiled weakened producer gate must be rejected by the ORIGINAL assertions.
negative=out/'negative';negative.mkdir()
pure=(root/'CommunityShaders/src/Features/DynamicCubemapSpecularPublication.h').read_text(encoding='utf-8-sig')
anchor='lane.filtered != Mask(identity.filterMips)'
if pure.count(anchor)!=2:raise RuntimeError('Negative mutation anchor drift')
(negative/'DynamicCubemapSpecularPublication.h').write_text(pure.replace(anchor,'false'),encoding='utf-8')
print('EXTRACTED_ACTUAL_IRRADIANCE_COMPRESS_AND_RESOURCE_API=PASS; protected scheduling/binder/cache bodies identical')
