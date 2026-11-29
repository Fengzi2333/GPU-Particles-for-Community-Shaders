"""Compile live production headers with FXC and execute via the Ribbon WARP host protocol."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
CS = ROOT / 'CommunityShaders'
LLF = CS / 'features/Light Limit Fix/Shaders'
GPU = CS / 'features/GPUParticles/Shaders'
PACKAGE = CS / 'package/Shaders'
FIXTURE = Path(__file__).with_suffix('.hlsl')
SENTINEL = 0xDECAFBAD
MAGIC = 0x31504758  # gpu_host: XGP1, mode 0 = compute
DIMS = (6, 4, 4)
CAMERA = (8., -4., 16.)
VIEW = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)
PROJECTION = (*VIEW[:12], 0, 0, 1, 0)  # clip.w = view.z


def run(args, log):
    proc = subprocess.run([str(a) for a in args], cwd=log.parent, capture_output=True, timeout=60)
    output = proc.stdout + proc.stderr
    log.write_bytes(output)
    if proc.returncode:
        raise RuntimeError(f'{args[0]} failed ({proc.returncode}): {output.decode(errors="replace")}')


def compile_shader(fxc, output, source, defines=(), *, ieee=False):
    args = [fxc, '/nologo', '/T', 'cs_5_0', '/E', 'main', '/O3', '/Ges',
            '/D', 'WINPC', '/D', 'DX11', '/D', 'COMPUTESHADER']
    if ieee:
        args += ['/Gis']
    for define in defines:
        args += ['/D', define]
    for inc in (PACKAGE, LLF, GPU, CS / 'features/Inverse Square Lighting/Shaders'):
        args += ['/I', inc]
    args += ['/Fo', output, source]
    run(args, output.with_suffix('.compile.log'))


def case(name, u, v, z, raster, point, channels, *, invalid_world=False):
    world = (CAMERA[0] + (2*u-1)*z, CAMERA[1] + (1-2*v)*z, CAMERA[2] + z)
    if invalid_world:
        world = (float('nan'), *world[1:])
    return name, struct.pack('<8f', u, v, z, 0, *world, 0), raster, point, channels


def execute(host, dxbc, label, cases, surface, *, frame_third=1, point_third=None,
            far=512., frame_projection=PROJECTION, point_dims=DIMS,
            grid_fault=None, native_index=None, surface_index=None, surface_channels=None):
    if point_third is None:
        point_third = frame_third
    far_near = bytearray(4096)
    feature = bytearray(4096)
    frame = bytearray(45*16)
    struct.pack_into('<2f', far_near, 33*16, 512., 2.)   # SharedData::CameraData
    struct.pack_into('<3I', feature, 10*16, *DIMS)       # LightLimitFixSettings::ClusterSize
    struct.pack_into('<32f', frame, 0, *VIEW, *frame_projection)
    struct.pack_into('<f', frame, 42*16+4, frame_third)  # FrameBuffer::FrameParams.y

    def point_constants(third, end, dims):
        return struct.pack('<40f8I', *VIEW, *PROJECTION, *CAMERA, 0, 2., end, third, 0,
                           *dims, 2, 3, 0, len(cases), 7)

    # Real LLF 80-byte light records, camera-relative light positions.
    lights = b''.join(struct.pack('<12f8I', *color, 1, 4096, 1/4096, 0, 0,
                                 0, 0, 2048, 0, *([0]*8))
                      for color in ((1, 0, 0), (0, 2, 0), (0, 0, 4)))
    grid = [struct.pack('<4I', 0, 1, 0, 0)] * 96  # clustered red plus extra blue
    grid[63] = struct.pack('<4I', 1, 1, 0, 0)     # first-person center: green plus blue
    if grid_fault == 'short':
        grid = grid[:1]
    elif grid_fault == 'full':
        grid[67] = struct.pack('<4I', 0, 256, 0, 0)
    elif grid_fault == 'bad_span':
        grid[67] = struct.pack('<4I', 2, 1, 0, 0)

    base = 60 if surface else 1
    srvs = [(0, 32, b''.join(c[1] for c in cases)), (base, 80, lights),
            (base+1, 4, struct.pack('<2I', 0, 1)), (base+2, 16, b''.join(grid)),
            (base+3, 96, bytes(96)), (base+4, 96, bytes(96))]
    uavs = [(0, 64, bytes([0xCC]) * (64*len(cases)))]
    cbs = [(7 if surface else 0, 0, point_constants(point_third, far, point_dims)),
           (5, 0, far_near), (6, 0, feature), (10, 0, point_constants(frame_third, far, point_dims)),
           (12, 0, frame)]
    request = dxbc.with_suffix(f'.{label}.request.bin')
    response = dxbc.with_suffix(f'.{label}.response.bin')
    data = struct.pack('<10I', MAGIC, 0, len(srvs), len(uavs), len(cbs), len(cases), 1, 1, 0, 0)
    for slot, stride, payload in srvs + uavs + cbs:
        data += struct.pack('<3I', slot, stride, len(payload)) + payload
    request.write_bytes(data)
    run([host, dxbc, request, response], dxbc.with_suffix(f'.{label}.warp.log'))
    output = response.read_bytes()
    if struct.unpack_from('<5I', output) != (MAGIC, 0, 1, 0, 64*len(cases)) or len(output) != 20 + 64*len(cases):
        raise RuntimeError(f'Unexpected WARP response: {response}')
    observations = []
    for (name, _, raster, point, channels), row in zip(cases, struct.iter_unpack('<8I8f', output[20:])):
        native = point if native_index is None else native_index
        if surface and surface_index is not None:
            point, channels = surface_index, surface_channels
        expected = (raster != SENTINEL, raster, point >= 0, max(point, 0), native >= 0, max(native, 0))
        if row[:6] != expected:
            raise AssertionError(f'{label}/{name}: actual {row[:6]}, expected {expected}')
        for j, channel in enumerate('RGB'):
            admitted, actual = row[12+j], row[8+j]
            if channels and not (math.isfinite(admitted) and admitted > 0):
                raise AssertionError(f'{label}/{name}: admitted {channel} not positive: {row}')
            if not math.isclose(actual, admitted if channel in channels else 0, rel_tol=2e-5, abs_tol=1e-6):
                raise AssertionError(f'{label}/{name}: expected {channels}, {channel}: gather {actual}, light {admitted}')
        observations.append([name, *row[:6], *row[8:11]])
    return observations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, required=True, help='existing Ribbon gpu_host.exe (WARP)')
    parser.add_argument('--ieee', action='store_true', help='use FXC /Gis for the non-finite far-plane case')
    parser.add_argument('--fxc', type=Path, default=Path(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')) /
                        'Windows Kits/10/bin/10.0.26100.0/x64/fxc.exe')
    args = parser.parse_args()
    host, fxc = args.host.resolve(strict=True), args.fxc.resolve(strict=True)
    output_root = CS / 'build/ALL/cluster-index-task3'
    output_root.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='run-', dir=output_root))
    print(f'Evidence: {out}', flush=True)

    # Hand-picked expected flat indices (6x4 cells per slice, z-split at 32).
    # No CPU log approximation or reimplementation of either wrapper.
    rejected, fallback = -1, 'RGB'
    interior = case('interior', .25, .75, 64, 67, 67, 'RB')
    all_cases = [interior,
                 case('z-below-split', .25, .75, 31.75, 43, 43, 'RB'),
                 case('z-at-split', .25, .75, 32, 67, 67, 'RB'),
                 case('z-above-split', .25, .75, 32.25, 67, 67, 'RB'),
                 case('xy-at-cell-edge', .5, .25, 64, 57, 57, 'RB'),
                 case('lowest-cell', .125, .125, 2.25, 0, 0, 'RB'),
                 case('highest-cell', .875, .875, 510, 95, 95, 'RB'),
                 case('near', .25, .75, 2, 19, rejected, fallback),
                 case('below-near', .25, .75, 1, 19, rejected, fallback),
                 case('far', .25, .75, 512, SENTINEL, rejected, fallback),
                 case('above-far', .25, .75, 768, SENTINEL, rejected, fallback),
                 case('left-edge', 0, .75, 64, 66, rejected, fallback),
                 case('right-edge', 1, .75, 64, SENTINEL, rejected, fallback),
                 case('top-edge', .25, 0, 64, 49, rejected, fallback),
                 case('bottom-edge', .25, 1, 64, SENTINEL, rejected, fallback),
                 case('nonfinite-world', .25, .75, 64, 67, rejected, '', invalid_world=True)]
    first_person = [case('interior-centered', .25, .75, 64, 63, 63, 'GB'),
                    case('near-before-centering', .25, .75, 2, 15, rejected, fallback),
                    case('offscreen-before-centering', 1.25, .75, 64, 63, rejected, fallback)]
    fallback_case = case('valid-index-but-invalid-grid', .25, .75, 64, 67, 67, fallback)
    rejected_case = case('rejected-snapshot', .25, .75, 64, 67, rejected, fallback)
    commands = [('third-person', all_cases, {}), ('first-person', first_person, {'frame_third': 0}),
                ('mode-source', [interior], {'point_third': 0, 'surface_index': 63, 'surface_channels': 'GB'}),
                ('projection-source', [rejected_case], {'frame_projection': (*VIEW[:12], 0, 0, 0, 0),
                                                        'native_index': 67, 'surface_index': 67, 'surface_channels': 'RB'}),
                ('invalid-depth-order', [rejected_case], {'far': 2.}),
                ('zero-dims', [rejected_case], {'point_dims': (6, 0, 4)})]
    # Stock FXC fast math can elide isfinite() on PointDepth.far, even in
    # the original shader. Test the source's Inf guard under IEEE strictness.
    if args.ieee:
        commands.append(('nonfinite-depth', [rejected_case], {'far': float('inf')}))
    commands += [(fault, [fallback_case], {'grid_fault': fault}) for fault in ('short', 'full', 'bad_span')]

    sources = (FIXTURE, LLF / 'LightLimitFix/Common.hlsli', LLF / 'LightLimitFix/LightLimitFix.hlsli',
               GPU / 'GPUParticles/PointLighting.hlsli', GPU / 'GPUParticles/MeshNativeReceiver.hlsli')
    sources_hash = lambda: {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources}
    identity = sources_hash()
    results = {}
    for surface in (False, True):
        mode = 'surface' if surface else 'legacy'
        dxbc = out / f'{mode}.dxbc'
        compile_shader(fxc, dxbc, FIXTURE, ('CLUSTER_PROBE_SURFACE',) if surface else (), ieee=args.ieee)
        for label, cases, settings in commands:
            results[f'{mode}/{label}'] = execute(host, dxbc, label, cases, surface, **settings)
    # Real entry points also exercise legacy PointLighting IWYU and LLF's global Common include.
    for shader in (GPU / 'GPUParticles/PointLightingCS.hlsl', GPU / 'GPUParticles/RibbonPointLightingCS.hlsl',
                   LLF / 'LightLimitFix/ClusterBuildingCS.hlsl', LLF / 'LightLimitFix/ClusterCullingCS.hlsl'):
        compile_shader(fxc, out / f'{shader.stem}.dxbc', shader)
    if identity != sources_hash():
        raise RuntimeError('Production/fixture source drift during test')
    (out / 'results.json').write_text(json.dumps({'sources': identity, 'results': results}, indent=2) + '\n', encoding='utf-8')
    print(f'PASS: {sum(map(len, results.values()))} WARP rows across {len(results)} dispatches; 4 production compute entries compiled.')


if __name__ == '__main__':
    main()
