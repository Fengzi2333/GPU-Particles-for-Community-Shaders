"""Isolated specialist output/compiler adapter; no report or historical GPU helper imports."""
import os
from pathlib import Path
import stat
import subprocess
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]

def output_directory(default):
    raw = os.environ.get('GPUPARTICLES_LEGACY_OUTPUT_ROOT')
    if not raw:
        return default
    candidate = Path(raw)
    if any(part.endswith(('.', ' ')) or ':' in part for part in candidate.parts[1:]):
        raise ValueError('Ambiguous evidence path')
    allowed = ROOT / 'CommunityShaders/build/ALL/mesh-20261114/legacy-regression01'
    resolved = candidate.absolute()
    if not resolved.is_relative_to(allowed) or resolved == allowed:
        raise ValueError('Specialist output must be below legacy-regression01')
    for ancestor in [*reversed(resolved.parents), resolved]:
        try:
            info = ancestor.lstat()
        except FileNotFoundError:
            continue
        if getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError('Reparse evidence ancestor')
        if not stat.S_ISDIR(info.st_mode):
            raise ValueError('Non-directory evidence ancestor')
    if default.is_relative_to(resolved):
        return default
    return resolved / default.relative_to(ROOT)

OUT = output_directory(ROOT / 'CommunityShaders/build/ALL/ribbon-20261111/consumer')
FXC = Path(r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe')
PREFIX = 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/'

def compile_shader(label, relative, profile, defines=(), extra_include=None):
    import hashlib
    label += '-' + hashlib.sha256((profile + ','.join(defines)).encode()).hexdigest()[:10]
    OUT.mkdir(parents=True, exist_ok=True)
    destination = OUT / (label + '.bin')
    command = [str(FXC), '/nologo', '/T', profile, '/E', 'main', '/O3', '/Ges', '/D', 'WINPC', '/D', 'DX11', '/D', {'vs':'VSHADER','ps':'PSHADER','cs':'COMPUTESHADER'}[profile[:2]]]
    for define in defines:
        command += ['/D', define]
    includes = [ROOT / 'CommunityShaders/features/GPUParticles/Shaders', ROOT / 'CommunityShaders/package/Shaders']
    if extra_include is not None:
        includes.append(extra_include)
    includes.append(ROOT / 'CommunityShaders/build/ALL/aio/Shaders')
    for include in includes:
        command += ['/I', str(include)]
    command += ['/Fo', str(destination), str(ROOT / relative)]
    process = subprocess.run(command, capture_output=True)
    (OUT / (label + '.log')).write_bytes(process.stdout + process.stderr)
    (OUT / (label + '.exit.txt')).write_text(str(process.returncode), encoding='utf-8')
    if process.returncode:
        raise RuntimeError(f'{label} compile exit={process.returncode}')
    return destination

def bytecode_alias(key):
    # Match the allocation-free C++ compiler boundary; keep paths below MAX_PATH.
    value = 2166136261
    for byte in key.encode('ascii'):
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return f'shader-{value:08x}.dxbc'

g = SimpleNamespace(compile_shader=compile_shader)
cases = SimpleNamespace(PREFIX=PREFIX)

if __name__ == '__main__':
    import sys
    if len(sys.argv) != 3 or sys.argv[1] != '--producer-shaders':
        raise SystemExit('Expected --producer-shaders <isolated directory>')
    OUT = output_directory(Path(sys.argv[2]))
    OUT.mkdir(parents=True, exist_ok=True)
    for label, stage, defines in [('emit-green','EmitCS',('GPUPARTICLES_RIBBON_CHAIN=1',)),('simulate','SimulateCS',()),('chain','RibbonChainCS',()),('chain-reset','RibbonChainCS',('GPUPARTICLES_RIBBON_RESET=1',)),('prepare','RibbonPrepareCS',()),('segments','RibbonSegmentsCS',())]:
        binary = compile_shader(label, PREFIX + stage + '.hlsl', 'cs_5_0', defines)
        (OUT / (label + '.dxbc')).write_bytes(binary.read_bytes())
