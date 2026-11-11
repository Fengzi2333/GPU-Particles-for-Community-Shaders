"""Seal this run's private evidence; never writes production or prior evidence files."""
from pathlib import Path
import collections
import datetime
import difflib
import hashlib
import json
import re
import shutil

ROOT = Path(__file__).resolve().parents[2]
RUN = ROOT / 'CommunityShaders/build/ALL/l4-cs-reuse-20261110'
OUT = RUN / 'implementation'

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def load(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))

def write_new(path, data):
    with path.open('x', encoding='utf-8', newline='\n') as stream:
        json.dump(data, stream, indent=2, ensure_ascii=False)
        stream.write('\n')

def native_body(text, name):
    start = text.index('float ' + name + '(')
    brace = text.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]

assert not (OUT / 'seal.json').exists(), 'Already sealed; do not overwrite evidence'
manifest = load(RUN / 'baseline-sha256.json')
stable = load(OUT / 'candidate-stable.json')
actual = []
protected = []
diff = []
for entry in manifest:
    path = ROOT / entry['path']
    sha = digest(path)
    if entry['role'] == 'protected':
        assert sha == entry['sha256'], entry['path']
        protected.append({'path': entry['path'], 'sha256': sha})
        continue
    frozen = next(row for row in stable['files'] if row['path'] == entry['path'])
    assert sha == frozen['sha256'], 'Candidate changed since stable: ' + entry['path']
    original = (RUN / 'baseline' / entry['path']).read_bytes()
    current = path.read_bytes()
    assert original != current, 'Expected exactly eight changed production files'
    old_crlf, new_crlf = original.count(b'\r\n'), current.count(b'\r\n')
    old_lf = original.count(b'\n') - old_crlf
    new_lf = current.count(b'\n') - new_crlf
    assert (old_crlf == 0) == (new_crlf == 0)
    assert (old_lf == 0) == (new_lf == 0)
    actual.append({'path': entry['path'], 'sha256': sha, 'bytes': len(current), 'crlf': new_crlf, 'bareLF': new_lf, 'totalLF': current.count(b'\n')})
    old = original.decode('utf-8')
    new = current.decode('utf-8')
    diff.extend(difflib.unified_diff(old.splitlines(True), new.splitlines(True), 'baseline/' + entry['path'], 'candidate/' + entry['path']))
    if entry['path'].endswith('ShadowSampling.hlsli'):
        for name in ('GetWorldShadow', 'GetLightingShadow'):
            assert native_body(old, name) == native_body(new, name), 'Native-only body changed'
        before = native_body(old, 'Get3DFilteredShadow')
        after = native_body(new, 'Get3DFilteredShadow')
        assert before.replace('GPUParticlesTransmittanceAtWorldPosition(', 'GetVolumeTransmittance(') == after
assert len(actual) == 8 and len(protected) == 17
with (OUT / 'change.diff').open('x', encoding='utf-8', newline='') as stream:
    stream.writelines(diff)

baseline = load(OUT / 'baseline-v4-results.json')
candidate = load(OUT / 'candidate-v3-results.json')
mutants = load(OUT / 'mutants-v4-results.json')
extended = load(OUT / 'extended-v4/results.json')
assert len(baseline) == 19 and len(candidate) == 23 and len(mutants) == 8
assert len(extended) == 12
root_comparisons = []
warning_baseline = collections.Counter()
warning_candidate = collections.Counter()
for before in baseline:
    after = next(row for row in candidate if row['name'] == before['name'])
    assert before['compileExit'] == before['executionExit'] == after['compileExit'] == after['executionExit'] == 0
    canonical_before = '\n'.join(before['output']).replace(str(OUT / 'baseline-v4'), 'FIXTURE')
    canonical_after = '\n'.join(after['output']).replace(str(OUT / 'candidate-v3'), 'FIXTURE')
    assert canonical_before == canonical_after, before['name']
    old_codes = re.findall(r'warning (X\d+):', (OUT / 'baseline-v4' / (before['name'] + '-compile.log')).read_text())
    new_codes = re.findall(r'warning (X\d+):', (OUT / 'candidate-v3' / (before['name'] + '-compile.log')).read_text())
    assert old_codes == new_codes, 'Added warning: ' + before['name']
    warning_baseline.update(old_codes)
    warning_candidate.update(new_codes)
    root_comparisons.append({'name': before['name'], 'outputsIdenticalAt9SignificantDigits': True, 'dxbcIdentical': before['sha256'] == after['sha256'], 'baselineSHA256': before['sha256'], 'candidateSHA256': after['sha256']})

for row in candidate:
    assert row['compileExit'] == row['executionExit'] == 0
for row in mutants:
    assert row['compileExit'] == 0 and row['executionExit'] == 1 and row['rejected']
    assert row['sha256'] != next(old for old in baseline if old['name'] == row['name'])['sha256']
    assert any('FAIL:' in line for line in row['output'])
for row in extended:
    assert row['compileExit'] == 0
    assert row['executionExit'] == (1 if row['expectedRejection'] else 0)
    if row['expectedRejection']:
        positive = next(old for old in extended if old['label'] == 'positive' and old['name'] == row['name'])
        assert row['sha256'] != positive['sha256']
        assert any('FAIL:' in line for line in row['output'])
    elif row['name'].startswith('api-'):
        assert not re.findall(r'warning (X\d+):', (OUT / 'extended-v4/positive' / (row['name'] + '-compile.log')).read_text()), 'New API fixture warning'

red = (OUT / 'api-red-v3/api-vsm-compile.log').read_text()
assert "undeclared identifier 'ShadowSampling::GetVolumeTransmittance'" in red
snapshot = OUT / 'harness'
snapshot.mkdir()
for path in sorted((ROOT / 'tools/gpuparticles-regression').glob('transmittance_cs_shadow_reuse_probe*')):
    if path.is_file():
        shutil.copyfile(path, snapshot / path.name)

summary = {
    'status': 'DONE_WITH_DISCLOSED_LIMITATIONS',
    'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
    'candidateStableMarkerSHA256': digest(OUT / 'candidate-stable.json'),
    'productFiles': actual,
    'protectedFiles': protected,
    'protectedCount': len(protected),
    'sourceReview': {'nativeOnlyBodiesUnchanged': ['GetWorldShadow', 'GetLightingShadow'], 'threeDimensionalFilterOnlyChangesTAdapter': True, 'diff': 'change.diff', 'originalLineEndingKindsPreserved': True, 'lineEndingCounting': 'crlf counts CRLF pairs; bareLF counts LF bytes not preceded by CR; totalLF=crlf+bareLF. The unchanged candidate-stable.json lf field means bareLF.'},
    'warp': {
        'driver': 'D3D_DRIVER_TYPE_WARP',
        'fixtureCompiler': 'fxc ps_5_0 /E probeMain',
        'fixtureCategories': {'completeProductionMaterialPSMain': 14, 'actualWaterSunAndSpatialMaterialOrPublicFunctions': 3, 'actualGPUParticlesLightingHelper': 2},
        'baselineCandidateComparisons': root_comparisons,
        'initialPublicAPIGreenCases': 4,
        'extendedActualAPIResourceCases': 6,
        'extendedGPUParticlesHelperCase': 1,
        'independentLiteralCases': ['T=1,.5,.25,1e-12', 'native on/off and shadow=0,.5,1', 'detailedShadow=0,.375,1 remains native-only', 'L4 disabled', 'invalid configuration, negative tau, NaN tau neutral', 'camera=1e9; rounded native relative position; original absolute=1,2,3', 'ShadowStrength=0,.5,1; lit off/on'],
        'semanticMutantsRejected': [{'label': row['label'], 'name': row['name'], 'sha256': row['sha256'], 'assertion': [line for line in row['output'] if 'FAIL:' in line]} for row in mutants + [r for r in extended if r['expectedRejection']]],
        'mutantCount': 13,
        'missingAPICompileRed': 'api-red-v3/api-vsm-compile.log',
        'baselineWarnings': dict(warning_baseline),
        'candidateWarnings': dict(warning_candidate),
        'newRootFixtureWarnings': 0,
        'finalNewAPIFixtureWarnings': 0,
        'finalTranscripts': ['final-run.log', 'final-api-run.log']
    },
    'validationBoundaries': {
        'actualRootMain234Matrix': 'Not run here; parent owns it. These are complete main-call fixtures, not /E main root-matrix claims.',
        'cppProductionBuild': 'Not run; no C++ production changes.',
        'packagingAndDeployment': 'Not run; explicitly excluded.',
        'gameAndHardwareGPUPerformance': 'Not run; user-owned. No hard-edge fix or performance claim.'
    },
    'assumptions': ['Approved scope is behavior-preserving interface convergence only; parent owns AGENTS/design and complete root compilation.', 'The baseline path is frozen source supplied by the parent.'],
    'disclosedExploration': ['Old spatial oracle used nearest-neighbor; this run independently models center-aligned bilinear tau plus cascade edge fade.', 'Early mutation overlay failed to override a relative include; final overlays copy all eight owned shaders and prove different DXBC.', 'Early water sun point was exactly neutral at both field edges; final surface=-32 catches the shifted endpoint.', 'Early constant-expression precision fixture was optimized; final fixture receives original absolute coordinates via a real cbuffer and rounded native input.', 'Expected mutant exit 1 initially propagated from PowerShell; final scripts explicitly reset LASTEXITCODE after validated expected rejection.', 'Repeated VSDevShell initialization in one process produced input-line-too-long shell diagnostics late in final-run.log; guarded initialization and a fresh-process API rerun are clean in final-api-run.log. Actual cl/fxc compile logs remain separately recorded.', 'Earlier exploratory artifacts are retained but final authoritative directories are baseline-v4, candidate-v3, mutants-v4, api-red-v3, extended-v4.']
}
write_new(OUT / 'summary.json', summary)
artifacts = []
for path in sorted(OUT.rglob('*')):
    if path.is_file() and path.name not in ('artifact-sha256.json', 'seal.json'):
        artifacts.append({'path': path.relative_to(OUT).as_posix(), 'sha256': digest(path), 'bytes': path.stat().st_size})
write_new(OUT / 'artifact-sha256.json', artifacts)
write_new(OUT / 'seal.json', {'status': 'SEALED', 'summarySHA256': digest(OUT / 'summary.json'), 'artifactManifestSHA256': digest(OUT / 'artifact-sha256.json'), 'artifactCount': len(artifacts), 'candidateStableMarkerSHA256': digest(OUT / 'candidate-stable.json')})
print(json.dumps(load(OUT / 'seal.json'), indent=2))
