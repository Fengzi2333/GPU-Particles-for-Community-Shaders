"""Compile real production methods with isolated dependency fault injection, not source assertions."""
import argparse
import json
import hashlib
import shutil
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
from legacy_regression_runtime import output_directory
import os
OUT = output_directory(ROOT / 'CommunityShaders/build/ALL/cross-billboard-20261111/worker/fix1')
OUT.mkdir(parents=True, exist_ok=True)
parser = argparse.ArgumentParser()
parser.add_argument('--phase', required=True, choices=['red', 'red02', 'red03', 'green'])
parser.add_argument('--source-root', type=Path, default=ROOT)
args = parser.parse_args()
phase = args.phase
source = args.source_root.resolve()
cpp = (source / 'CommunityShaders/src/Features/GPUParticles.cpp').read_text(encoding='utf-8')
header = (source / 'CommunityShaders/src/Features/GPUParticles.h').read_text(encoding='utf-8')
(OUT / 'cross_fix1_runtime.inc').write_text('#include "' + (source / 'CommunityShaders/src/Features/GPUParticlesCrossRuntime.h').as_posix() + '"\n', encoding='utf-8')


def function(signature):
    start = cpp.index(signature)
    opening = cpp.index('{', start)
    depth = 0
    # These selected methods have balanced braces even inside their format strings/comments.
    for index in range(opening, len(cpp)):
        if cpp[index] == '{':
            depth += 1
        elif cpp[index] == '}':
            depth -= 1
            if not depth:
                return cpp[start:index+1]
    raise ValueError(signature)


frame_update = function('void GPUParticles::EnsureUpdatedForFrame(GPUParticlesFrame::Phase a_phase)')
deferred_clear = 'void GPUParticles::ApplyShaderCacheClear()' in cpp
methods = [function('void GPUParticles::BuildRenderGroups()'), function('void GPUParticles::ClearShaderCache()'), frame_update]
if deferred_clear:
    methods.append(function('void GPUParticles::ApplyShaderCacheClear()'))
start = cpp.index('const bool crossDrawReady =', cpp.index('void GPUParticles::Draw()'))
end = cpp.index('// The sprite and the per emitter table', start)
preparation = cpp[start:end]
# Capture the real admission result. Older recorded snapshots exposed it per group.
sorted_emitters = 'std::vector<bool> sortedEmitters(' in preparation
if not sorted_emitters and 'std::vector<bool> groupUsable(' not in preparation:
    raise ValueError('Unknown Cross draw admission boundary')
observations = ['drawCrossReady = crossDrawReady;']
if 'const bool ribbonDrawReady =' in preparation:
    observations.append('(void)ribbonDrawReady;')
observations.append('drawSortedEmitters = sortedEmitters;' if sorted_emitters else 'drawGroupUsable = groupUsable;')
methods.append('void GPUParticles::ExecuteDrawPreparation() {\n' + preparation + '\n' + '\n'.join(observations) + '\n}\n')
layout = {
    'CROSS_FIXTURE_SORTED_EMITTERS': sorted_emitters,
    'CROSS_FIXTURE_LEGACY_PIXEL_SHADERS': 'renderPSPremultiplied;' in header,
    'CROSS_FIXTURE_DEFERRED_CLEAR': deferred_clear,
    'CROSS_FIXTURE_NATIVE_CONTACT': 'nativeContactSlots' in frame_update,
    'CROSS_FIXTURE_SCREEN_SPACE_BOUNCE': 'screenSpaceBounce = {};' in cpp,
}
(OUT / 'cross_fix1_layout.inc').write_text(''.join(f'#define {key} {int(value)}\n' for key, value in layout.items()), encoding='utf-8')
(OUT / 'cross_fix1_production.inc').write_text('\n'.join(methods), encoding='utf-8')
extra = []
for signature in ['bool CrossReady() const;', 'bool PrepareCrossDraws();']:
    if signature in header:
        extra.append(signature)
(OUT / 'cross_fix1_methods.inc').write_text('\n'.join(extra), encoding='utf-8')
extra_members = ''
if 'struct CrossDrawConstants' in header:
    start = header.index('struct CrossDrawConstants')
    end = header.index('crossDrawConstants;', start) + len('crossDrawConstants;')
    extra_members = header[start:end]
(OUT / 'cross_fix1_members.inc').write_text(extra_members, encoding='utf-8')
compile_command = (['cl.exe', '/nologo', '/std:c++latest', '/EHsc', '/W4', '/WX', '/I' + str(OUT), '/I' + str(ROOT / 'tools/gpuparticles-regression'), str(ROOT / 'tools/gpuparticles-regression/cross_fix1_fixture.cpp'), '/Fe:' + str(OUT / 'cross_fix1.exe'), '/Fo:' + str(OUT / 'cross_fix1.obj')]
    if os.environ.get('GPUPARTICLES_LEGACY_OUTPUT_ROOT') else [str(ROOT / 'tools/gpuparticles-regression/cross_fix1_run.bat')])
compiled = subprocess.run(compile_command, cwd=ROOT, capture_output=True)
(OUT / f'{phase}-compile.log').write_bytes(compiled.stdout + compiled.stderr)
print(f'COMPILE_EXIT={compiled.returncode}')
if compiled.returncode:
    print((compiled.stdout+compiled.stderr).decode('utf-8', errors='replace'))
    sys.exit(compiled.returncode)
shutil.copy2(OUT / 'cross_fix1.exe', OUT / f'{phase}-cross_fix1.exe')
results = []
for finding in ['F1', 'F2', 'F2-additive', 'F2-cache', 'F3', 'F3-stale', 'F4']:
    command = [str(OUT / 'cross_fix1.exe'), finding]
    process = subprocess.run(command, cwd=ROOT, capture_output=True)
    log = OUT / f'{phase}-{finding}.log'
    log.write_bytes(process.stdout + process.stderr)
    result = {'finding': finding, 'command': command, 'exit': process.returncode, 'output': process.stdout.decode('utf-8', errors='replace'), 'log': str(log)}
    results.append(result)
    print(f'{finding}_EXIT={process.returncode}: {result["output"].strip()}')
source_hashes = {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in [source / 'CommunityShaders/src/Features/GPUParticles.cpp', source / 'CommunityShaders/src/Features/GPUParticles.h', source / 'CommunityShaders/src/Features/GPUParticlesCrossRuntime.h', ROOT / 'tools/gpuparticles-regression/cross_fix1_fixture.cpp']}
(OUT / f'{phase}-results.json').write_text(json.dumps({'compile_exit': 0, 'source_sha256': source_hashes, 'executable': str(OUT / f'{phase}-cross_fix1.exe'), 'results': results}, indent=2), encoding='utf-8')
if phase.startswith('red'):
    expected = all(item['exit'] == 1 for item in results)
else:
    expected = all(item['exit'] == 0 for item in results)
summary = {'phase': phase, 'expected_outcomes_observed': expected}
for name in ['red', 'red02', 'red03', 'green']:
    path = OUT / f'{name}-results.json'
    if path.exists():
        summary[name] = json.loads(path.read_text(encoding='utf-8'))
(OUT.parent / 'fix1-tests.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
sys.exit(0 if expected else 1)
