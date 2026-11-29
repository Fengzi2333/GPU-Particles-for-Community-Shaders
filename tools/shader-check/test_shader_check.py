"""Bounded real-FXC tests, not the expensive production cold gate.

Run: python -B tools/shader-check/test_shader_check.py
All fixtures/evidence live under CommunityShaders/build/ALL/shader-check-tests.
Uses only Python's standard library, the installed FXC and the production runner.
"""
from __future__ import annotations

import argparse
import base64
import copy
from contextlib import contextmanager
import importlib.util
from itertools import product
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading
import time
import uuid

SPEC = importlib.util.spec_from_file_location('shader_check', Path(__file__).with_name('shader_check.py'))
gate = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gate)
ROOT = gate.ROOT
NATIVE = gate.native
AUDIT, INTERVALS, AUDIT_LOCK = [], [], threading.Lock()
MATRIX_COUNT = 2127
MESH_COUNT = 1882


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def audit(event, args):
    if event == 'subprocess.Popen':
        executable, argv, cwd, _env = args
        if isinstance(argv, str):
            argv = [token['value'] for token in gate.tokenize(argv)]
        if Path(str(executable or argv[0])).name.lower() == 'fxc.exe':
            with AUDIT_LOCK:
                AUDIT.append({'time_ns': time.perf_counter_ns(), 'argv': list(argv), 'cwd': str(cwd),
                              'kind': 'preprocess' if '/P' in argv else 'compile'})


sys.addaudithook(audit)


def timed_native(argv, cwd, timeout=900):
    before = time.perf_counter_ns()
    result = NATIVE(argv, cwd, timeout)
    after = time.perf_counter_ns()
    with AUDIT_LOCK:
        INTERVALS.append({'start_ns': before, 'end_ns': after,
                          'kind': 'preprocess' if '/P' in argv else 'compile'})
    return result


gate.native = timed_native


def make_job(compiler, cwd, name, source, extra=()):
    argv = [str(compiler), '/nologo', '/O3', '/Ges', '/T', 'ps_5_0', '/E', 'main',
            *extra, '/I', 'high', '/I', 'low', '/Fo', f'bin/{name}.bin', f'src/{source}.hlsl']
    return dict(ordinal={'A': 1, 'B': 2, 'C': 3, 'WARN': 4, 'LARGE': 5}[name], marker=name + '_EXIT',
                argv=argv, cwd=str(cwd), **gate.command_info(argv, cwd))


def alter(job, old, new):
    result = copy.deepcopy(job)
    result['argv'][result['argv'].index(old)] = new
    result.update(gate.command_info(result['argv'], Path(result['cwd'])))
    return result


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8', newline='\n')


def binary(job):
    return (Path(job['cwd']) / job['/Fo']).read_bytes()


def reference(job, result, streams=False):
    """A fresh unwrapped FXC invocation, with byte-for-byte DXBC comparison."""
    before = binary(job)
    direct = timed_native(job['argv'], job['cwd'])
    check(direct['exit'] == 0, 'Direct FXC oracle failed: ' + direct['stderr'])
    check(binary(job) == before and gate.is_dxbc(before), 'DXBC differs from direct original-argv FXC')
    check(gate.sha(before) == result['binary_sha256'], 'Reported DXBC hash differs')
    if streams:
        for name in ('stdout', 'stderr'):
            check(direct[name + '_b64'] == result[name + '_b64'], 'Native diagnostic stream bytes differ')
    return {'marker': job['marker'], 'sha256': gate.sha(before), 'direct_exit': direct['exit']}


def matrix_audit(compiler, out):
    current = gate.stable_bytes(gate.BAT)
    text = current.decode('utf-8-sig')
    jobs = gate.Expander(text, compiler).parse()
    check(len(jobs) == MATRIX_COUNT, 'Production stage count differs')
    mesh_count = sum(job['marker'].startswith('MESH_') for job in jobs)
    check(mesh_count == MESH_COUNT, 'Mesh count differs')
    sun_shadow = [(job['/T'], job['defines'], Path(job['source']).name)
                  for job in jobs if job['marker'] == 'MESH_SUN_SHADOW_VS_EXIT']
    check(sun_shadow == [('vs_5_0', ['VSHADER'], 'MeshSunShadowVS.hlsl')], 'Native Mesh sun depth VS coverage differs')
    check(current.count(b'\r\n') == current.count(b'\n'), 'BAT lost its CRLF convention')
    check(not any(d.split('=', 1)[0] == 'GPUPARTICLES_PREMULTIPLIED'
                  for job in jobs for d in job['defines']), 'Retired shader switch still compiled')

    # Assert marker-to-define identity as well as cardinality: accidentally swapping
    # the clip/Ribbon/lighting bits can keep the total right but change coverage.
    def check_family(prefix, filename, fixed, toggles):
        expected = {prefix + ''.join(map(str, bits)) + '_EXIT':
                    [*fixed, *(d for bit, d in zip(bits, toggles) if bit)]
                    for bits in product((0, 1), repeat=len(toggles))}
        members = [job for job in jobs if job['marker'].startswith(prefix)]
        check({job['marker']: job['defines'] for job in members} == expected, prefix + ' matrix differs')
        check(all(job['/T'] == 'ps_5_0' and Path(job['source']).name == filename for job in members),
              prefix + ' source/profile differs')
        return len(members)

    lighting = ('IBL', 'SKYLIGHTING', 'SSGI', 'VOLUMETRIC_SHADOWS')
    clip = 'GPUPARTICLES_CLIP_PROBE=1'
    ribbon = 'GPUPARTICLES_RIBBON_RENDER=1'
    shared = ('WINPC', 'DX11', 'PSHADER')
    ribbon_count = check_family('RIBBON_PS_', 'RenderPS.hlsl', (*shared, ribbon), (*lighting, clip))
    mesh_ps_count = check_family('MESH_PS_', 'MeshRenderPS.hlsl', shared,
                                 (*lighting, clip, 'INVERSE_SQUARE_LIGHTING=1', 'DYNAMIC_CUBEMAPS=1', ribbon))
    sprite = {job['marker']: job['defines'] for job in jobs if job['marker'].startswith('RENDER_PS_')}
    check(sprite == {
        'RENDER_PS_EXIT': ['PSHADER'],
        'RENDER_PS_PROBE_EXIT': ['PSHADER', clip],
        'RENDER_PS_SKYLIGHTING_EXIT': ['PSHADER', 'SKYLIGHTING=1'],
        'RENDER_PS_SSGI_VOLUMETRIC_SHADOWS_SKYLIGHTING_PROBE_EXIT':
            ['PSHADER', 'SSGI=1', 'VOLUMETRIC_SHADOWS=1', 'SKYLIGHTING=1', clip],
        'RENDER_PS_IBL_EXIT': ['PSHADER', 'IBL'],
        'RENDER_PS_IBL_SKYLIGHTING_EXIT': ['PSHADER', *lighting[:2]],
        'RENDER_PS_IBL_ALL_EXIT': ['PSHADER', *lighting],
        'RENDER_PS_IBL_ALL_PROBE_EXIT': ['PSHADER', *lighting, clip],
    }, 'Standalone RenderPS coverage differs')
    result = {'count': len(jobs), 'mesh_count': mesh_count, 'crlf_preserved': True,
              'sprite_ps_count': len(sprite), 'ribbon_ps_count': ribbon_count, 'mesh_ps_count': mesh_ps_count,
              'native_fxc_invocations': 0, 'stage_list_sha256': gate.sha(current)}
    negatives = {
        'unknown_main': text.replace('setlocal', 'setlocal\r\nwhoami', 1),
        'unknown_routine': text.replace('set "VOLUME_DEFINES="', 'whoami\r\nset "VOLUME_DEFINES="', 1),
        'unknown_flag': text.replace('/nologo /T vs_5_0', '/nologo /UNSUPPORTED /T vs_5_0', 1),
        'missing_marker': text.replace('echo RENDER_VS_EXIT=%ERRORLEVEL%', 'echo MISSING_MARKER', 1),
        'duplicate_marker': text.replace('echo RENDER_VS_CULLED_EXIT=', 'echo RENDER_VS_EXIT=', 1),
        'unknown_variable': text.replace('%VOLUME_DEFINES% /I', '%UNKNOWN_DEFINES% /I', 1),
        'unknown_loop': text.replace('for %%A in (0 1)', 'for /L %%A in (0,1,1)', 1),
        'wrong_routine_arity': text.replace('call :CHECK_RIBBON_VS ADDITIVE ""', 'call :CHECK_RIBBON_VS ADDITIVE "" EXTRA', 1),
    }
    rejected = []
    for name, changed in negatives.items():
        try:
            gate.Expander(changed, compiler).parse()
        except RuntimeError as error:
            rejected.append({'test': name, 'error': str(error)})
        else:
            raise AssertionError('Parser accepted malformed stage list: ' + name)
    result['negative_tests'] = rejected
    gate.dump(out / 'matrix-audit.json', result)
    return result


class Suite:
    def __init__(self, compiler, out):
        self.compiler, self.out = compiler, out
        self.fixture = out / 'fixture'
        self.state = out / 'state'
        self.results, self.oracles = [], []
        for name in ('src', 'high', 'low', 'bin'):
            (self.fixture / name).mkdir(parents=True, exist_ok=True)
        self.secret = 'DO_NOT_LOG_SHADER_CONTENT_' + uuid.uuid4().hex
        write(self.fixture / 'low/nested.hlsli', '#define NESTED 2.0\n')
        write(self.fixture / 'low/shared.hlsli', '#define SHARED 3.0\n')
        write(self.fixture / 'low/empty.hlsli', '// empty but active dependency\n')
        write(self.fixture / 'low/inactive.hlsli', '#error inactive include must not be opened\n')
        write(self.fixture / 'low/outer.hlsli', '#include "nested.hlsli"\n#include "shared.hlsli"\n#include "empty.hlsli"\n')
        self.source_a = ('// ' + self.secret + '\n#ifndef SCALE\n#define SCALE 1.0\n#endif\n'
                         '#include "outer.hlsli"\n'
                         '#if 0\n#include "inactive.hlsli"\n#endif\n'
                         '#if defined(__SHADER_TARGET_MAJOR) || defined(__SHADER_TARGET_MINOR)\n'
                         '#error Unexpected implicit target macros in FXC; dependency method needs review\n#endif\n'
                         'float4 main(float4 p:SV_POSITION):SV_TARGET{return p + (SHARED + NESTED) * SCALE + 1.0;}\n')
        write(self.fixture / 'src/a.hlsl', self.source_a)
        write(self.fixture / 'src/b.hlsl', '#include "shared.hlsli"\n'
              'float4 main(float4 p:SV_POSITION):SV_TARGET{return p * SHARED;}\n')
        write(self.fixture / 'src/c.hlsl', 'float4 main():SV_TARGET{return 0.25;}\n')
        write(self.fixture / 'src/warn.hlsl', 'float4 main(float4 p:SV_POSITION):SV_TARGET{float3 v=p;return float4(v,1);}\n')
        self.jobs = [make_job(compiler, self.fixture, name, source) for name, source in
                     (('A', 'a'), ('B', 'b'), ('C', 'c'), ('WARN', 'warn'))]

    def run(self, name, expected, jobs=None, full=False, success=True, state=None, compiler=None, oracle=True):
        jobs = jobs if jobs is not None else self.jobs
        compiler = compiler or self.compiler
        first = len(AUDIT)
        result = gate.Runner(jobs, compiler, state=state or self.state,
                             log=self.out / 'logs' / (name + '.log'), workers=4, full=full).run()
        calls = copy.deepcopy(AUDIT[first:])
        actual = [call for call in calls if call['kind'] == 'compile']
        compiled = [r['marker'] for r in result['results'] if r['compiler_exit'] is not None]
        check(set(compiled) == {marker + '_EXIT' for marker in expected} and len(actual) == len(expected),
              f'{name}: unexpected real compilation set/count: {compiled}, actual={len(actual)}')
        check(result['fxc_compile_calls'] == len(actual), name + ': native audit and compiler counter disagree')
        check(result['fxc_preprocess_calls'] == len([c for c in calls if c['kind'] == 'preprocess']),
              name + ': native audit and preprocessor counter disagree')
        check((result['exit'] == 0) == success, name + ': wrong observed run return code')
        check((result['failed'] == 0) == success, name + ': wrong failure statistics')
        aggregate = (self.out / 'logs' / (name + '.log')).read_text(encoding='utf-8')
        for job, item in zip(jobs, result['results'], strict=True):
            check(f"{job['marker']}={item['exit']}" in aggregate, 'Original EXIT marker/code missing')
            for stream in ('stdout', 'stderr'):
                raw = (Path(result['run_dir']) / f"{item['ordinal']:04d}.{stream}.log").read_bytes()
                check(raw == base64.b64decode(item[stream + '_b64']), 'Raw native stream file differs')
            if success and oracle and item['compiler_exit'] is not None:
                self.oracles.append(reference(job, item, streams=True))
        evidence = {'test': name, 'exit': result['exit'], 'seconds': result['seconds'],
                    'compiled': len(actual), 'preprocessed': result['fxc_preprocess_calls'],
                    'cache_hits': result['cache_hits'], 'failed': result['failed'],
                    'run_dir': result['run_dir'], 'actual_calls': calls}
        self.results.append(evidence)
        print('TEST_PASS=' + name)
        return result

    def execute(self):
        cold = self.run('01-cold', ['A', 'B', 'C', 'WARN'])
        warm = self.run('02-warm', [])
        cold_bins = {r['marker']: r['binary_sha256'] for r in cold['results']}
        check(cold_bins == {r['marker']: r['binary_sha256'] for r in warm['results']}, 'Warm DXBC differs')
        cold_warning = cold['results'][3]
        check('warning X3206' in cold_warning['stderr'] + cold_warning['stdout'], 'Warning fixture emitted no warning')
        check(cold_warning['stderr_b64'] == warm['results'][3]['stderr_b64'] and
              cold_warning['stdout_b64'] == warm['results'][3]['stdout_b64'], 'Cache lost original warning streams')
        closure = {Path(item['path']).name for item in cold['results'][0]['certificate']['files']}
        check({'a.hlsl', 'outer.hlsli', 'nested.hlsli', 'shared.hlsli', 'empty.hlsli'} == closure,
              'Real macro/nested/empty include closure differs')
        self.source_a = self.source_a.replace('+ 1.0;', '+ 2.0;')
        write(self.fixture / 'src/a.hlsl', self.source_a)
        changed = self.run('03-direct-source', ['A'])
        check(changed['results'][0]['binary_sha256'] != cold_bins['A_EXIT'], 'Direct edit did not change DXBC')
        write(self.fixture / 'low/nested.hlsli', '#define NESTED 5.0\n')
        self.run('04-nested-include', ['A'])
        write(self.fixture / 'low/shared.hlsli', '#define SHARED 7.0\n')
        self.run('05-shared-related-only', ['A', 'B'])
        write(self.fixture / 'low/inactive.hlsli', '#error CHANGED_INACTIVE_SECRET\n')
        self.run('06-inactive-include', [])
        write(self.fixture / 'low/unrelated.hlsli', '#error unrelated new sibling\n')
        self.run('07-unrelated-sibling', [])
        path = self.fixture / 'src/a.hlsl'
        before = path.stat()
        self.source_a = self.source_a.replace('+ 2.0;', '+ 3.0;')
        write(path, self.source_a)
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
        self.run('08-mtime-restored', ['A'])
        index = self.jobs[0]['argv'].index('/I')
        self.jobs[0]['argv'][index:index] = ['/D', 'SCALE=2']
        self.jobs[0].update(gate.command_info(self.jobs[0]['argv'], self.fixture))
        self.run('09-macro-identity', ['A'])
        self.jobs[0] = alter(self.jobs[0], 'ps_5_0', 'ps_4_0')
        self.run('10-profile-identity', ['A'])
        self.jobs[0] = alter(self.jobs[0], '/O3', '/O0')
        self.run('11-flag-identity', ['A'])
        shutil.copytree(self.fixture / 'low', self.fixture / 'alternate')
        self.jobs[0] = alter(self.jobs[0], 'low', 'alternate')
        self.run('12-include-root-identity', ['A'])
        argv = self.jobs[0]['argv']
        first, second = argv.index('/O0'), argv.index('/Ges')
        argv[first], argv[second] = argv[second], argv[first]
        self.jobs[0].update(gate.command_info(argv, self.fixture))
        self.run('13-ordered-argv-identity', ['A'])
        toolchain = self.out / 'toolchain'
        toolchain.mkdir()
        other_compiler = toolchain / 'fxc.exe'
        shutil.copy2(self.compiler, other_compiler)
        dll = self.compiler.parent / 'd3dcompiler_47.dll'
        if dll.is_file():
            shutil.copy2(dll, toolchain / dll.name)
        other_job = copy.deepcopy(self.jobs[0])
        other_job['argv'][0] = str(other_compiler)
        copied = self.run('14-compiler-path-identity', ['A'], [other_job], compiler=other_compiler)
        timestamp = other_compiler.stat()
        with other_compiler.open('ab') as stream:
            stream.write(b'\x00SHADER_CHECK_PE_OVERLAY\x00')
        os.utime(other_compiler, ns=(timestamp.st_atime_ns, timestamp.st_mtime_ns))
        overlaid = self.run('15-compiler-content-identity', ['A'], [other_job], compiler=other_compiler)
        check(copied['results'][0]['key'] != overlaid['results'][0]['key'], 'Compiler content change reused old key')
        if dll.is_file():
            copied_dll = toolchain / dll.name
            stamp = copied_dll.stat()
            with copied_dll.open('ab') as stream:
                stream.write(b'\x00SHADER_CHECK_DLL_OVERLAY\x00')
            os.utime(copied_dll, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            changed_dll = self.run('15b-compiler-DLL-content-identity', ['A'], [other_job], compiler=other_compiler)
            check(changed_dll['results'][0]['key'] != overlaid['results'][0]['key'], 'Compiler DLL change reused old key')
        self.run('16-original-compiler', [])
        write(self.fixture / 'high/outer.hlsli', '#define SHARED 19.0\n#define NESTED 23.0\n')
        shadow = self.run('17-new-higher-priority-shadow', ['A'])
        check(any(Path(item['path']) == self.fixture / 'high/outer.hlsli'
                  for item in shadow['results'][0]['certificate']['files']), 'New shadow not actually used')
        self.source_a = self.source_a.replace('float4 main', '#if defined(OPTIONAL)\n#include "optional.hlsli"\n#endif\nfloat4 main')
        write(self.fixture / 'src/a.hlsl', self.source_a)
        write(self.fixture / 'high/optional.hlsli', '#define UNUSED_OPTIONAL 1\n')
        self.run('18-conditional-source', ['A'])
        write(self.fixture / 'high/optional.hlsli', '#define UNUSED_OPTIONAL 2\n')
        self.run('19-inactive-defined-branch', [])
        index = self.jobs[0]['argv'].index('/I')
        self.jobs[0]['argv'][index:index] = ['/D', 'OPTIONAL=1']
        self.jobs[0].update(gate.command_info(self.jobs[0]['argv'], self.fixture))
        self.run('20-activate-conditional-include', ['A'])
        write(self.fixture / 'high/optional.hlsli', '#define UNUSED_OPTIONAL 3\n')
        self.run('21-active-conditional-include', ['A'])
        write(self.fixture / 'src/a.hlsl', self.source_a.replace('return p +', 'return UNKNOWN_SHADER_TOKEN +'))
        entries = len(list((self.state / 'cache').glob('*.json')))
        self.run('22-compile-failure', ['A'], success=False, oracle=False)
        self.run('23-repeated-failure-not-cached', ['A'], success=False, oracle=False)
        check(len(list((self.state / 'cache').glob('*.json'))) == entries, 'Failed compile published a success entry')
        self.source_a = self.source_a.replace('+ 3.0;', '+ 4.0;')
        write(self.fixture / 'src/a.hlsl', self.source_a)
        self.run('24-fix-failure', ['A'])
        write(self.fixture / 'src/a.hlsl', '#include "absent.hlsli"\n' + self.source_a)
        self.run('25-preprocess-failure', [], success=False, oracle=False)
        self.run('26-repeated-preprocess-failure', [], success=False, oracle=False)
        write(self.fixture / 'src/a.hlsl', self.source_a)
        restored = self.run('27-restore-valid-source', [])
        output = Path(self.jobs[0]['cwd']) / self.jobs[0]['/Fo']
        output.write_bytes(b'DXBC_BROKEN_CONTAINER')
        self.run('28-corrupt-DXBC', ['A'])
        output.rename(output.with_suffix('.held'))
        current = self.run('29-missing-DXBC', ['A'])
        entry = self.state / 'cache' / (current['results'][0]['key'] + '.json')
        entry.write_text('{BROKEN_JSON', encoding='utf-8')
        self.run('30-corrupt-cache', ['A'])
        entry.rename(entry.with_suffix('.held'))
        self.run('31-missing-cache', ['A'])
        self.run('32-full-forces-real-FXC', ['A', 'B', 'C', 'WARN'], full=True)
        self.run('33-warm-after-full', [])

        mutation_state = self.out / 'mutation-state'
        original_native = gate.native
        mutated = False
        def mutate_during_compile(argv, cwd, timeout=900):
            nonlocal mutated
            if '/P' not in argv and not mutated:
                mutated = True
                stamp = path.stat()
                data = path.read_bytes()
                path.write_bytes(data + b'// transient edit, restored before native compile\n')
                path.write_bytes(data)
                os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                time.sleep(0.02)
            return original_native(argv, cwd, timeout)
        gate.native = mutate_during_compile
        try:
            unstable = self.run('34-change-and-restore-during-run', ['A'], [self.jobs[0]],
                                state=mutation_state, success=False, oracle=False)
        finally:
            gate.native = original_native
        check(not unstable['inputs_stable'] and not list((mutation_state / 'cache').glob('*.json')),
              'Unstable run cached/reported success')
        self.worker_tests()
        self.bat_tests()
        # >64 KiB preprocessor output forces multiple pipe reads and exercises
        # backpressure. No preprocessed source is ever a filesystem/log artifact.
        large = ''.join(f'static const float v{i:05d}={i}.0;\n' for i in range(4000))
        write(self.fixture / 'src/large.hlsl', '// ' + self.secret + '\n' + large +
              'float4 main():SV_TARGET{return 0.5;}\n')
        large_job = make_job(self.compiler, self.fixture, 'LARGE', 'large')
        self.run('38-large-preprocessor-pipe', ['LARGE'], [large_job])
        self.run('39-large-pipe-warm', [], [large_job])
        for case in self.results:
            log = self.out / 'logs' / (case['test'] + '.log')
            if log.exists():
                check(self.secret not in log.read_text(encoding='utf-8'), 'Preprocessed source leaked into aggregate log')
            summary_path = Path(case['run_dir']) / 'summary.json' if 'run_dir' in case else None
            if summary_path and summary_path.exists():
                check(self.secret not in summary_path.read_text(encoding='utf-8'), 'Source leaked into JSON evidence')
        events = [(item['start_ns'], 1) for item in INTERVALS] + [(item['end_ns'], -1) for item in INTERVALS]
        concurrent, maximum = 0, 0
        for _when, delta in sorted(events):
            concurrent += delta
            maximum = max(maximum, concurrent)
        check(maximum >= 2, 'Parallel real FXC calls did not overlap')
        return {'cold_seconds': cold['seconds'], 'warm_seconds': warm['seconds'],
                'cold_compile_calls': cold['fxc_compile_calls'], 'warm_compile_calls': warm['fxc_compile_calls'],
                'maximum_overlapping_native_calls': maximum, 'direct_DXBC_oracle_comparisons': len(self.oracles),
                'note': 'Times measure only these four tiny offline shaders, not the production matrix or game wait time.'}

    def worker_tests(self):
        plan = self.out / 'worker-plan.json'
        gate.dump(plan, [self.jobs[0]])
        audit_path = self.out / 'worker-native-audit.json'
        worker_log = self.out / 'worker.log'
        args = [sys.executable, '-B', str(Path(__file__).resolve()), '--worker', str(plan),
                '--state', str(self.state), '--log', str(worker_log), '--audit', str(audit_path)]
        lock = gate.RunLock(self.state / 'run.lock')
        try:
            blocked = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        finally:
            lock.close()
        check(blocked.returncode == 2 and b'owns the output/cache lock' in blocked.stderr and
              json.loads(audit_path.read_text(encoding='utf-8')) == [], 'Concurrent process was not safely rejected')
        self.results.append({'test': '35-concurrent-process-lock', 'exit': blocked.returncode, 'compiled': 0})
        source_path = self.fixture / 'src/a.hlsl'
        original = source_path.read_bytes()
        source_path.write_bytes(original.replace(b'return p +', b'return MISSING_WORKER_TOKEN +'))
        try:
            failed = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        finally:
            source_path.write_bytes(original)
        worker_calls = json.loads(audit_path.read_text(encoding='utf-8'))
        check(failed.returncode == 1 and sum(item['kind'] == 'compile' for item in worker_calls) == 1,
              'Real compile failure did not propagate nonzero across the Python process boundary')
        check('A_EXIT=' in worker_log.read_text(encoding='utf-8'), 'Subprocess failure lost EXIT marker')
        self.results.append({'test': '36-subprocess-real-failure-exit', 'exit': failed.returncode,
                             'compiled': 1, 'actual_calls': worker_calls})

    def bat_tests(self):
        # Use PowerShell's normal BAT dispatch, not a separate fake expander.
        bat = str(gate.BAT).replace("'", "''")
        script = f"& '{bat}' --list --filter ANCHOR_PROBE_VS_EXIT; exit $LASTEXITCODE"
        result = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', script],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, cwd=ROOT)
        check(result.returncode == 0 and f'SHADER_CHECK_MATRIX={MATRIX_COUNT} '.encode() in result.stdout and
              b'ANCHOR_PROBE_VS_EXIT' in result.stdout, 'BAT incremental entry dispatch failed')
        script = f"& '{bat}' --jobs 0; exit $LASTEXITCODE"
        invalid = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', script],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, cwd=ROOT)
        check(invalid.returncode == 2, 'BAT failed to propagate a real nonzero runner code')
        self.results.append({'test': '37-BAT-dispatch-and-exit', 'list_exit': result.returncode,
                             'invalid_jobs_exit': invalid.returncode, 'compiled': 0})


class BoundarySuite:
    """Independent fixtures for offline-review01; never edit its retained files."""
    def __init__(self, compiler, out, expect_bugs=False):
        self.compiler, self.out, self.expect_bugs = compiler, out, expect_bugs
        self.results, self.oracles = [], []

    def fixture(self, name, missing=False):
        case = self.out / name
        cwd = case / 'fixture'
        for folder in ('src', 'low') + (() if missing else ('high',)):
            (cwd / folder).mkdir(parents=True)
        source = cwd / 'src/main.hlsl'
        write(cwd / 'low/chosen.hlsli', '#define VALUE float4(0.25,0.5,0.75,1)\n')
        write(source, '#include "chosen.hlsli"\nfloat4 main():SV_TARGET{return VALUE;}\n')
        argv = [str(self.compiler), '/nologo', '/O3', '/Ges', '/T', 'ps_5_0', '/E', 'main',
                '/I', 'high', '/I', 'low', '/Fo', 'bin/shader.bin', 'src/main.hlsl']
        job = dict(ordinal=1, marker='REVIEW_EXIT', argv=argv, cwd=str(cwd),
                   **gate.command_info(argv, cwd))
        return case, cwd, source, job

    def runner(self, case, job, name='gate'):
        return gate.Runner([job], self.compiler, state=case / 'state',
                           log=case / 'logs' / (name + '.log'), workers=1)

    def save(self, name, first, **values):
        item = {'test': name, **values, 'actual_calls': copy.deepcopy(AUDIT[first:])}
        self.results.append(item)
        gate.dump(self.out / 'review-cases.json', self.results)
        print(('REVIEW_BUG_REPRODUCED=' if self.expect_bugs else 'TEST_PASS=') + name, flush=True)

    def missing_root(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('missing-include-root', missing=True)
        # Let Runner create /Fo and log/cache directories, rather than hiding
        # its self-notification problem by pre-creating them in the fixture.
        runner = self.runner(case, job)
        checked = runner.run()
        check(checked['results'][0]['compiler_exit'] == 0, 'Missing-root native compilation failed')
        before = binary(job)
        direct = timed_native(job['argv'], job['cwd'])
        check(direct['exit'] == 0 and gate.is_dxbc(before) and binary(job) == before,
              'Missing-root gate DXBC differs from direct FXC')
        self.oracles.append({'marker': job['marker'], 'sha256': gate.sha(before), 'direct_exit': direct['exit']})
        check((checked['exit'] != 0) == self.expect_bugs, 'Missing-root review boundary behaved unexpectedly')
        warm = None
        if not self.expect_bugs:
            warm = self.runner(case, job, 'warm').run()
            check(warm['exit'] == 0 and warm['cache_hits'] == 1 and warm['fxc_compile_calls'] == 0,
                  'Missing include root did not support a valid warm hit')
        self.save('40-missing-root-no-output-self-notification', first, exit=checked['exit'],
                  inputs_stable=checked['inputs_stable'], native_exit=checked['results'][0]['compiler_exit'],
                  direct_dxbc_match=True, run_dir=checked['run_dir'],
                  warm_run=warm['run_dir'] if warm else None)

    def late_edit(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('late-input-edit')
        runner = self.runner(case, job)
        original_dump, original_log = gate.dump, runner.write_log
        log_complete, edited = False, False
        def completed_log(summary):
            nonlocal log_complete
            original_log(summary)
            log_complete = True
        def edit_on_final_summary(path, value):
            nonlocal edited
            if path == runner.run_dir / 'summary.json' and log_complete and value['exit'] == 0 and not edited:
                edited = True
                write(source, source.read_text(encoding='utf-8') + '\n#error EDIT_DURING_FINAL_EVIDENCE\n')
                time.sleep(0.03)
                check(not runner.watch.unchanged(), 'Late edit did not signal the real Windows watcher')
            return original_dump(path, value)
        runner.write_log = completed_log
        gate.dump = edit_on_final_summary
        try:
            checked = runner.run()
        finally:
            gate.dump = original_dump
        direct = timed_native(job['argv'], job['cwd'])
        check(edited and direct['exit'] != 0 and checked['results'][0]['compiler_exit'] == 0,
              'Late-edit direct FXC counterexample did not execute')
        check((checked['exit'] == 0) == self.expect_bugs, 'Late final-summary edit was not handled as expected')
        saved = json.loads((runner.run_dir / 'summary.json').read_text(encoding='utf-8'))
        check(saved['exit'] == checked['exit'], 'Final summary disagrees with returned status')
        if not self.expect_bugs:
            check(not saved['inputs_stable'] and saved['failed'] == 1,
                  'Late edit did not rewrite failure evidence')
            check('REVIEW_EXIT=2' in (case / 'logs/gate.log').read_text(encoding='utf-8'),
                  'Late edit left a successful aggregate EXIT marker')
            retry = self.runner(case, job, 'retry-current-input').run()
            check(retry['exit'] != 0 and retry['cache_hits'] == 0,
                  'Changed invalid source reused the previously valid binary')
        self.save('41-late-final-summary-edit', first, exit=checked['exit'],
                  inputs_stable=checked['inputs_stable'], native_exit=checked['results'][0]['compiler_exit'],
                  current_direct_exit=direct['exit'], current_direct_stderr=direct['stderr'],
                  run_dir=checked['run_dir'], final_failure_evidence=not self.expect_bugs)

    def stage_list_race(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('stage-list-after-validation')
        (cwd / 'bin').mkdir()
        (case / 'logs').mkdir()
        argv = job['argv'].copy()
        for index in (argv.index('/I') + 1, argv.index('/I', argv.index('/I') + 2) + 1,
                      argv.index('/Fo') + 1, len(argv) - 1):
            argv[index] = str(cwd / argv[index])
        command = '"%FXC%" ' + ' '.join('"' + token + '"' if ' ' in token else token
                                        for token in argv[1:]) + gate.REDIRECT
        text = ('@echo off\nsetlocal\ncd /d "' + str(gate.CS) + '"\nset "LOG=' + str(ROOT / '_shader-check.log') + '"\n'
                'set "FXC=fxc"\nwhere fxc >nul 2>nul || set "FXC=' + gate.FALLBACK + '"\n'
                'echo === SHADER CHECK === > "%LOG%"\necho RUN=%DATE% %TIME% >> "%LOG%"\n'
                'echo SRC=%CD% >> "%LOG%"\necho FXC=%FXC% >> "%LOG%"\n' + command + '\n'
                'echo REVIEW_EXIT=%ERRORLEVEL% >> "%LOG%"\necho === DONE === >> "%LOG%"\nexit /b 0\n')
        bat = case / 'temporary-stage-list.bat'
        write(bat, text)
        old_bytes = bat.read_bytes()
        old_job = gate.Expander(text, self.compiler).parse()[0]
        initial_direct = timed_native(old_job['argv'], old_job['cwd'])
        check(initial_direct['exit'] == 0, 'Original fixture stage did not compile')
        old_binary = binary(old_job)
        original_bat, original_stable, original_runner = gate.BAT, gate.stable_bytes, gate.Runner
        reads, captured = 0, {}
        class SandboxedRunner(original_runner):
            def __init__(inner, jobs, compiler, **kwargs):
                super().__init__(jobs, compiler, state=case / 'state', log=case / 'logs/gate.log', **kwargs)
                captured['run_dir'] = str(inner.run_dir)
                captured['stage_list'] = kwargs.get('stage_list')
        def change_after_validation(path):
            nonlocal reads
            data = original_stable(path)
            if Path(path) == bat:
                reads += 1
                if reads == 2:
                    write(bat, text.replace('/E main', '/E NEW_ENTRY_AFTER_VALIDATION'))
                    captured['validation_returned_old_bytes'] = True
            return data
        gate.BAT, gate.stable_bytes, gate.Runner = bat, change_after_validation, SandboxedRunner
        error, code, native_start = '', None, len(AUDIT)
        try:
            try:
                code = gate.main(['--fxc', str(self.compiler), '--jobs', '1'])
            except RuntimeError as failure:
                error, code = str(failure), 2
            gate_calls = copy.deepcopy(AUDIT[native_start:])
            current_job = gate.Expander(bat.read_text(encoding='utf-8'), self.compiler).parse()[0]
            current_direct = timed_native(current_job['argv'], current_job['cwd'])
        finally:
            gate.BAT, gate.stable_bytes, gate.Runner = original_bat, original_stable, original_runner
        check(captured.get('validation_returned_old_bytes') and current_direct['exit'] != 0,
              'Stage-list preparation race or its direct native counterexample was not exercised')
        check((code == 0) == self.expect_bugs, 'Old expanded jobs were accepted against a new BAT identity')
        if not self.expect_bugs:
            check('stage list changed after expansion' in error.lower() and not gate_calls,
                  'Mismatched expansion provenance was not rejected before FXC')
            check(captured['stage_list']['sha256'] == gate.sha(old_bytes) and
                  captured['stage_list']['sha256'] != gate.sha(bat.read_bytes()), 'Plan lost its original immutable SHA')
            check(not list((case / 'state/cache').glob('*.json')), 'Rejected stage plan published a cache entry')
        else:
            check(binary(old_job) == old_binary, 'Old plan did not produce its known direct DXBC')
        self.save('42-stage-list-sha-bound-to-expanded-plan', first, exit=code, error=error,
                  gate_native_calls=gate_calls, plan_sha256=gate.sha(old_bytes),
                  current_bat_sha256=gate.sha(bat.read_bytes()), original_direct_exit=initial_direct['exit'],
                  original_dxbc_sha256=gate.sha(old_binary), current_direct_exit=current_direct['exit'],
                  current_direct_stderr=current_direct['stderr'], **captured)

    def root_created_during_run(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('missing-root-created-during-run', missing=True)
        (cwd / 'bin').mkdir()
        before = timed_native(job['argv'], job['cwd'])
        check(before['exit'] == 0, 'Missing-root baseline direct FXC failed')
        old_binary = binary(job)
        original_native, created = gate.native, False
        def create_before_compile(argv, cwd_arg, timeout=900):
            nonlocal created
            if '/P' not in argv and not created:
                created = True
                write(cwd / 'high/chosen.hlsli', '#define VALUE float4(0.9,0.8,0.7,1)\n')
                time.sleep(0.03)
            return original_native(argv, cwd_arg, timeout)
        gate.native = create_before_compile
        try:
            checked = self.runner(case, job).run()
        finally:
            gate.native = original_native
        check(created and checked['exit'] != 0 and not checked['inputs_stable'] and
              checked['results'][0]['compiler_exit'] == 0, 'Creating a missing shadow root was not rejected')
        current_binary = binary(job)
        direct = timed_native(job['argv'], job['cwd'])
        check(direct['exit'] == 0 and binary(job) == current_binary and old_binary != current_binary,
              'New-root direct DXBC did not prove the changed include selection')
        check(not list((case / 'state/cache').glob('*.json')), 'New root during compilation cached a success')
        self.save('43-missing-root-creation-remains-detectable', first, exit=checked['exit'],
                  inputs_stable=checked['inputs_stable'], native_exit=checked['results'][0]['compiler_exit'],
                  original_dxbc_sha256=gate.sha(old_binary), current_dxbc_sha256=gate.sha(current_binary),
                  current_direct_exit=direct['exit'], direct_dxbc_match=True, run_dir=checked['run_dir'])

    def execute(self):
        self.missing_root()
        self.late_edit()
        self.stage_list_race()
        self.root_created_during_run()
        return {'expected_old_bugs': self.expect_bugs, 'tests': self.results, 'oracles': self.oracles}


class SetupWindowSuite(BoundarySuite):
    """Fresh positive/negative controls for classification-to-watch setup races."""
    def save(self, name, first, **values):
        self.results.append({'test': name, **values, 'actual_calls': copy.deepcopy(AUDIT[first:])})
        gate.dump(self.out / 'setup-cases.json', self.results)
        print(('SETUP_BUG_REPRODUCED=' if self.expect_bugs else 'TEST_PASS=') + name, flush=True)

    def unchanged_setup(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('unchanged-setup')
        write(cwd / 'high/chosen.hlsli', '#define VALUE float4(0.1,0.2,0.3,1)\n')
        cold = self.runner(case, job, 'cold').run()
        check(cold['exit'] == 0 and cold['fxc_compile_calls'] == 1, 'Stable setup cold control failed')
        self.oracles.append(reference(job, cold['results'][0], streams=True))
        warm = self.runner(case, job, 'warm').run()
        check(warm['exit'] == 0 and warm['inputs_stable'] and warm['cache_hits'] == 1 and
              warm['fxc_compile_calls'] == 0 and
              warm['results'][0]['binary_sha256'] == cold['results'][0]['binary_sha256'],
              'Unchanged setup no longer supports a correct warm hit')
        self.save('44-unchanged-watch-setup-control', first, exit=warm['exit'],
                  cold_run=cold['run_dir'], run_dir=warm['run_dir'],
                  warm_compile_calls=warm['fxc_compile_calls'], direct_dxbc_match=True)

    def setup_window_race(self, nested=False):
        first = len(AUDIT)
        name = 'ancestor-setup-window' if nested else 'root-setup-window'
        case, cwd, source, job = self.fixture(name)
        top = cwd / 'high'
        root = top / 'inner' if nested else top
        if nested:
            job = alter(job, 'high', 'high/inner')
        chosen = root / 'chosen.hlsli'
        version_a = '#define VALUE float4(0.1,0.2,0.3,1)\n'
        version_b = '#define VALUE float4(0.9,0.8,0.7,1)\n'
        write(chosen, version_a)
        cold = self.runner(case, job, 'cold').run()
        check(cold['exit'] == 0, 'Setup-race cold seed failed')
        baseline = binary(job)
        (case / 'baseline.dxbc').write_bytes(baseline)
        held = case / 'held-high'
        top.rename(held)
        output = Path(job['cwd']) / job['/Fo']
        instance = self.runner(case, job, 'warm-raced')
        original_is_dir, original_stable, original_preprocess = Path.is_dir, gate.stable_bytes, gate.preprocess
        injected = {}
        probe = top if nested else root
        def appear_after_first_missing_classification(path):
            result = original_is_dir(path)
            frame = sys._getframe(1)
            if path == probe and not result and not injected and frame.f_code.co_filename == str(Path(gate.__file__)):
                if nested:
                    # The actual input root remains missing here. Its first
                    # missing ancestor appears before watch selection finishes.
                    top.mkdir()
                else:
                    held.rename(top)
                injected.update(created_after_missing_probe=True, probe_path=str(path),
                                first_probe_result=result, root_present_after_probe=original_is_dir(root))
            return result
        def materialize_before_preprocess(job_arg):
            if nested and injected and not original_is_dir(root):
                (held / 'inner').rename(root)
                injected['root_created_before_preprocess'] = True
            return original_preprocess(job_arg)
        def edit_after_certificate(path):
            data = original_stable(path)
            if Path(path) == output and injected and not injected.get('content_edited'):
                write(chosen, version_b)
                time.sleep(0.03)
                injected.update(content_edited=True, watch_unchanged_after_edit=instance.watch.unchanged())
            return data
        Path.is_dir, gate.stable_bytes, gate.preprocess = (appear_after_first_missing_classification,
                                                        edit_after_certificate, materialize_before_preprocess)
        error, warm, warm_start = '', None, len(AUDIT)
        try:
            try:
                warm = instance.run()
                code = warm['exit']
            except RuntimeError as failure:
                error, code = str(failure), 2
        finally:
            Path.is_dir, gate.stable_bytes, gate.preprocess = original_is_dir, original_stable, original_preprocess
        warm_calls = copy.deepcopy(AUDIT[warm_start:])
        accepted = binary(job)
        (case / 'post-raced-run.dxbc').write_bytes(accepted)
        check(injected.get('created_after_missing_probe') and injected['first_probe_result'] is False,
              'Actual first missing-directory classification was not exercised')
        if self.expect_bugs:
            check(warm and code == 0 and warm['inputs_stable'] and warm['cache_hits'] == 1 and
                  warm['fxc_compile_calls'] == 0 and injected.get('content_edited') and
                  injected.get('watch_unchanged_after_edit') and accepted == baseline,
                  'Expected pre-fix incorrect HIT was not reproduced')
        else:
            check(code == 2 and 'classification changed during watch setup' in error.lower() and not warm_calls,
                  'Changed first classification was not rejected before any FXC/cache lookup')
            check(not injected.get('content_edited'), 'Rejected setup continued into cache acceptance')
        # Under the fix the guard fires before the late edit can execute. Apply
        # it now, outside the rejected run, to retain a real DXBC counterexample.
        if nested and not root.is_dir():
            (held / 'inner').rename(root)
        write(chosen, version_b)
        direct = timed_native(job['argv'], job['cwd'])
        current = binary(job)
        (case / 'current-input.dxbc').write_bytes(current)
        check(direct['exit'] == 0 and current != baseline and gate.is_dxbc(current),
              'Real FXC did not establish distinct current-input DXBC')
        retry = self.runner(case, job, 'stable-version-b').run()
        check(retry['exit'] == 0 and retry['fxc_compile_calls'] == 1 and
              retry['results'][0]['key'] != cold['results'][0]['key'] and binary(job) == current,
              'Stable current input did not invalidate the old certificate correctly')
        self.oracles.append(reference(job, retry['results'][0], streams=True))
        stable_warm = self.runner(case, job, 'stable-version-b-warm').run()
        check(stable_warm['exit'] == 0 and stable_warm['cache_hits'] == 1 and
              stable_warm['fxc_compile_calls'] == 0 and binary(job) == current,
              'Post-rejection stable retry could not obtain a correct warm hit')
        self.save('46-ancestor-first-classification-window' if nested else '45-root-first-classification-window', first,
                  exit=code, error=error, gate_native_calls=warm_calls,
                  unsafe_hit=bool(warm and code == 0 and warm['cache_hits'] == 1 and accepted != current),
                  cold_run=cold['run_dir'], raced_run=str(instance.run_dir), run_dir=retry['run_dir'],
                  stable_warm_run=stable_warm['run_dir'],
                  baseline_dxbc_sha256=gate.sha(baseline), post_raced_run_sha256=gate.sha(accepted),
                  current_direct_exit=direct['exit'], current_direct_dxbc_sha256=gate.sha(current),
                  cold_key=cold['results'][0]['key'], retry_key=retry['results'][0]['key'], **injected)

    def execute(self):
        self.unchanged_setup()
        self.setup_window_race()
        self.setup_window_race(nested=True)
        return {'expected_setup_bug': self.expect_bugs, 'tests': self.results, 'oracles': self.oracles}


class ToolActivitySuite(BoundarySuite):
    """Real tool-search activity; PATH changes are confined to this test process."""
    @contextmanager
    def search_path(self, directory):
        original = os.environ.get('PATH')
        os.environ['PATH'] = (original or '') + os.pathsep + str(directory)
        try:
            yield
        finally:
            if original is None:
                os.environ.pop('PATH', None)
            else:
                os.environ['PATH'] = original

    def save(self, name, first, **values):
        self.results.append({'test': name, **values, 'actual_calls': copy.deepcopy(AUDIT[first:])})
        gate.dump(self.out / 'tool-cases.json', self.results)
        print(('TOOL_NOISE_BUG_REPRODUCED=' if self.expect_bugs else 'TEST_PASS=') + name, flush=True)

    def same_identity(self, before, job):
        return before == gate.tool_identity(self.compiler, (Path(job['cwd']),))

    def dll_bytes(self):
        name = gate.compiler_imports(self.compiler)['compiler_dlls'][0]
        path = self.compiler.parent / name
        if not path.is_file():
            path = Path(os.environ['SystemRoot']) / 'System32' / name
        return name, path.read_bytes()

    def noise(self, missing=False):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('noise-missing-parent' if missing else 'noise-existing-parent')
        search = case / 'missing-program-bin/child' if missing else case / 'program-bin'
        if not missing:
            search.mkdir()
        def activity(tag):
            name = (case if missing else search) / ('unrelated-' + tag)
            if missing:
                name.mkdir()
            else:
                name.write_bytes(b'normal unrelated tool activity\n')
            name.rename(case / ('retained-unrelated-' + tag))
            time.sleep(0.03)
        original_native, injected = gate.native, False
        def during_compile(argv, cwd_arg, timeout=900):
            nonlocal injected
            if '/P' not in argv and not injected:
                injected = True
                activity('cold')
            return original_native(argv, cwd_arg, timeout)
        with self.search_path(search):
            before = gate.tool_identity(self.compiler, (cwd,))
            gate.native = during_compile
            try:
                cold = self.runner(case, job, 'cold-with-noise').run()
            finally:
                gate.native = original_native
            check(injected and cold['results'][0]['compiler_exit'] == 0 and self.same_identity(before, job),
                  'Noise control changed actual tool identity or did not compile')
            image = binary(job)
            direct = timed_native(job['argv'], job['cwd'])
            check(direct['exit'] == 0 and binary(job) == image and gate.is_dxbc(image), 'Noise DXBC differs from direct FXC')
            check((cold['exit'] != 0) == self.expect_bugs, 'Unrelated tool-name noise changed gate acceptance')
            warm = None
            if not self.expect_bugs:
                original_pp = gate.preprocess
                def noisy_preprocess(job_arg):
                    result = original_pp(job_arg)
                    activity('warm')
                    return result
                gate.preprocess = noisy_preprocess
                try:
                    warm = self.runner(case, job, 'warm-with-noise').run()
                finally:
                    gate.preprocess = original_pp
                check(warm['exit'] == 0 and warm['cache_hits'] == 1 and warm['fxc_compile_calls'] == 0 and
                      self.same_identity(before, job), 'Unrelated tool noise prevented a valid warm hit')
                check(cold['watch']['tools']['ignored_events'] > 0 and not cold['watch']['tools']['signals'] and
                      not cold['watch']['source']['signals'], 'Noise diagnostic did not distinguish ignored tool events')
                self.oracles.append(reference(job, warm['results'][0]))
            self.save('48-unrelated-missing-search-ancestor-noise' if missing else '47-unrelated-tool-parent-noise', first,
                      exit=cold['exit'], native_exit=cold['results'][0]['compiler_exit'], tools_unchanged=True,
                      direct_dxbc_match=True, run_dir=cold['run_dir'], warm_run=warm['run_dir'] if warm else None)

    def restored_candidate(self, ancestor=False):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('restored-tool-ancestor' if ancestor else 'restored-tool-candidate')
        search = case / 'first-missing/child' if ancestor else case / 'program-bin'
        if not ancestor:
            search.mkdir()
        dll_name, blob = self.dll_bytes()
        original_pp = gate.preprocess
        with self.search_path(search):
            cold = self.runner(case, job, 'cold').run()
            check(cold['exit'] == 0, 'Candidate restore seed failed')
            before = gate.tool_identity(self.compiler, (cwd,))
            def transient_preprocess(job_arg):
                result = original_pp(job_arg)
                if ancestor:
                    target = search / dll_name
                    target.parent.mkdir(parents=True)
                    target.write_bytes(blob)
                    search.parent.rename(case / 'retained-transient-tree')
                else:
                    target = search / dll_name.upper()
                    target.write_bytes(blob)
                    with target.open('ab') as stream:
                        stream.write(b'\x00transient candidate overlay\x00')
                    target.rename(case / 'retained-transient-dll')
                time.sleep(0.03)
                return result
            gate.preprocess = transient_preprocess
            try:
                rejected = self.runner(case, job, 'warm-restored-candidate').run()
            finally:
                gate.preprocess = original_pp
            check(rejected['exit'] != 0 and not rejected['inputs_stable'] and rejected['cache_hits'] == 0 and
                  rejected['fxc_compile_calls'] == 0 and self.same_identity(before, job),
                  'Candidate appear/change/restore escaped event protection')
            signals = rejected['watch']['tools']['signals']
            expected_name = 'first-missing' if ancestor else dll_name
            check(any(event.get('file_name', '').casefold() == expected_name.casefold() for event in signals) and
                  not rejected['watch']['source']['signals'], 'Candidate event lost its relevant name/kind metadata')
            retry = self.runner(case, job, 'stable-retry').run()
            check(retry['exit'] == 0 and retry['cache_hits'] == 1, 'Stable retry after candidate rejection failed')
            self.oracles.append(reference(job, retry['results'][0]))
            self.save('50-real-tool-ancestor-appear-restore' if ancestor else '49-real-tool-candidate-change-restore', first,
                      exit=rejected['exit'], tools_unchanged=True, signals=signals,
                      run_dir=rejected['run_dir'], retry_run=retry['run_dir'])

    def existing_file_lock(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('existing-tool-file-lock')
        search = case / 'program-bin'
        search.mkdir()
        name, blob = self.dll_bytes()
        candidate = search / name
        candidate.write_bytes(blob)
        original_native, denied = gate.native, False
        def try_write(argv, cwd_arg, timeout=900):
            nonlocal denied
            if '/P' not in argv:
                try:
                    with candidate.open('ab'):
                        pass
                except PermissionError:
                    denied = True
            return original_native(argv, cwd_arg, timeout)
        with self.search_path(search):
            gate.native = try_write
            try:
                checked = self.runner(case, job).run()
            finally:
                gate.native = original_native
            check(denied and checked['exit'] == 0 and candidate.read_bytes() == blob,
                  'Existing tool-file read-share lock was weakened')
            self.oracles.append(reference(job, checked['results'][0]))
        self.save('51-existing-tool-read-share-lock', first, exit=checked['exit'], write_denied=denied,
                  run_dir=checked['run_dir'])

    def ancestor_install_window(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('tool-ancestor-install-window')
        search = case / 'first-missing/child'
        top = search.parent
        original_is_dir, injected = Path.is_dir, False
        def appear_after_probe(path):
            nonlocal injected
            value = original_is_dir(path)
            frame = sys._getframe(1)
            if path == top and not value and not injected and frame.f_code.co_filename == str(Path(gate.__file__)):
                top.mkdir()
                injected = True
            return value
        with self.search_path(search):
            cold = self.runner(case, job, 'cold').run()
            check(cold['exit'] == 0, 'Tool setup window seed failed')
            Path.is_dir = appear_after_probe
            warm, code, error, start = None, None, '', len(AUDIT)
            try:
                try:
                    warm = self.runner(case, job, 'raced-setup').run()
                    code = warm['exit']
                except RuntimeError as failure:
                    code, error = 2, str(failure)
            finally:
                Path.is_dir = original_is_dir
            calls = copy.deepcopy(AUDIT[start:])
            check(injected and code == 2 and not calls and 'classification changed during tool watch setup' in error.lower(),
                  'Tool ancestor installation reused a later classification')
            stable = self.runner(case, job, 'stable-retry').run()
            check(stable['exit'] == 0 and stable['cache_hits'] == 1, 'Stable ancestor-setup retry failed')
            self.oracles.append(reference(job, stable['results'][0]))
        self.save('52-tool-ancestor-first-classification-window', first, exit=code, error=error,
                  gate_native_calls=calls, run_dir=stable['run_dir'])

    def notification_overflow(self):
        first = len(AUDIT)
        case, cwd, source, job = self.fixture('tool-notification-overflow')
        search = case / 'program-bin'
        search.mkdir()
        original_watch, original_native = gate.ToolWatch, gate.native
        class TinyBufferWatch(original_watch):
            def __init__(self, targets):
                super().__init__(targets, buffer_size=64)
        injected = False
        def overflow_before_compile(argv, cwd_arg, timeout=900):
            nonlocal injected
            if '/P' not in argv and not injected:
                injected = True
                path = search / ('unrelated-' + 'n' * 120)
                path.write_bytes(b'overflow control')
                path.rename(case / 'retained-overflow-noise')
                time.sleep(0.03)
            return original_native(argv, cwd_arg, timeout)
        with self.search_path(search):
            gate.ToolWatch, gate.native = TinyBufferWatch, overflow_before_compile
            try:
                checked = self.runner(case, job).run()
            finally:
                gate.ToolWatch, gate.native = original_watch, original_native
            check(injected and checked['exit'] != 0 and checked['results'][0]['compiler_exit'] == 0 and
                  any(event['reason'] == 'notification_overflow' for event in checked['watch']['tools']['signals']),
                  'Real ReadDirectoryChangesW overflow did not fail closed')
        self.save('53-real-tool-notification-overflow', first, exit=checked['exit'],
                  signals=checked['watch']['tools']['signals'], run_dir=checked['run_dir'])

    def execute(self):
        self.noise()
        self.noise(missing=True)
        if not self.expect_bugs:
            self.restored_candidate()
            self.restored_candidate(ancestor=True)
            self.existing_file_lock()
            self.ancestor_install_window()
            self.notification_overflow()
        return {'expected_tool_noise_bug': self.expect_bugs, 'tests': self.results, 'oracles': self.oracles}


def worker(args):
    try:
        jobs = json.loads(Path(args.worker).read_text(encoding='utf-8'))
        result = gate.Runner(jobs, jobs[0]['argv'][0], state=Path(args.state), log=Path(args.log)).run()
        return result['exit']
    except RuntimeError as error:
        print(str(error), file=sys.stderr)
        return 2
    finally:
        gate.dump(Path(args.audit), AUDIT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fxc', default=gate.FALLBACK)
    parser.add_argument('--worker')
    parser.add_argument('--state')
    parser.add_argument('--log')
    parser.add_argument('--audit')
    parser.add_argument('--label', default='shader-check', help='label for new, never-overwritten evidence')
    parser.add_argument('--review-only', action='store_true', help='run the independent offline-review boundary fixtures')
    parser.add_argument('--expect-review-bugs', action='store_true', help='pre-fix reproduction only; requires --review-only')
    parser.add_argument('--setup-only', action='store_true', help='run independent watch-installation window fixtures')
    parser.add_argument('--expect-setup-bug', action='store_true', help='pre-fix setup reproduction; requires --setup-only')
    parser.add_argument('--tools-only', action='store_true', help='run isolated tool-notification fixtures')
    parser.add_argument('--expect-tool-noise-bug', action='store_true', help='pre-fix noise reproduction; requires --tools-only')
    args = parser.parse_args()
    check(re.fullmatch(r'[A-Za-z0-9_-]+', args.label), 'Invalid evidence label')
    check(not args.expect_review_bugs or args.review_only, '--expect-review-bugs requires --review-only')
    check(not args.expect_setup_bug or args.setup_only, '--expect-setup-bug requires --setup-only')
    check(not args.expect_tool_noise_bug or args.tools_only, '--expect-tool-noise-bug requires --tools-only')
    check(sum((args.review_only, args.setup_only, args.tools_only)) <= 1, 'Choose only one focused fixture suite')
    if args.worker:
        return worker(args)
    compiler = Path(args.fxc).resolve(strict=True)
    out = ROOT / 'CommunityShaders/build/ALL/shader-check-tests' / (
        args.label + '-' + time.strftime('%Y%m%d-%H%M%S') + '-' + uuid.uuid4().hex[:8])
    out.mkdir(parents=True)
    print('TEST_EVIDENCE=' + str(out), flush=True)
    focused = args.review_only or args.setup_only or args.tools_only
    suite = Suite(compiler, out) if not focused else None
    boundaries = BoundarySuite(compiler, out / 'review-boundaries', args.expect_review_bugs)
    setup_windows = SetupWindowSuite(compiler, out / 'setup-boundaries', args.expect_setup_bug)
    tool_activity = ToolActivitySuite(compiler, out / 'tool-boundaries', args.expect_tool_noise_bug)
    try:
        matrix = matrix_audit(compiler, out) if not focused else None
        measurements = suite.execute() if suite else None
        review = boundaries.execute() if not (args.setup_only or args.tools_only) else None
        setup = setup_windows.execute() if not (args.review_only or args.tools_only) else None
        tools = tool_activity.execute() if not (args.review_only or args.setup_only) else None
        report = {'passed': True, 'label': args.label, 'review_only': args.review_only, 'setup_only': args.setup_only,
                  'tests': (suite.results if suite else []) + boundaries.results + setup_windows.results + tool_activity.results,
                  'matrix': matrix, 'measurements': measurements, 'review_boundaries': review, 'setup_boundaries': setup,
                  'tool_boundaries': tools,
                  'oracles': (suite.oracles if suite else []) + boundaries.oracles + setup_windows.oracles + tool_activity.oracles,
                  'actual_fxc_calls': len(AUDIT),
                  'actual_compile_calls_in_this_process_including_oracles': sum(c['kind'] == 'compile' for c in AUDIT),
                  'actual_preprocess_calls_in_this_process': sum(c['kind'] == 'preprocess' for c in AUDIT)}
        gate.dump(out / 'result.json', report)
        gate.dump(out / 'native-invocations.json', AUDIT)
        gate.dump(out / 'native-intervals.json', INTERVALS)
        print('SHADER_CHECK_TESTS=PASS ' + json.dumps(measurements))
        return 0
    except BaseException as error:
        gate.dump(out / 'result.json', {'passed': False, 'error': str(error),
                                        'completed': (suite.results if suite else []) + boundaries.results + setup_windows.results + tool_activity.results})
        gate.dump(out / 'native-invocations.json', AUDIT)
        raise


if __name__ == '__main__':
    sys.exit(main())
