"""Extract only the static statue from the user-supplied SSE NIF; never modify the original."""
from __future__ import annotations
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import struct

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Temp/magestatue.nif'
SOURCE_SHA = '180066f9388ebafa00e88b788c13ce63a3993d44b2e64d31bcfbad10c25de1b6'


def read_nif(raw: bytes) -> dict:
    """Bounded SSE 20.2.0.7/12/100 block-table reader, not a general NIF engine."""
    cursor = raw.index(b'\n') + 1
    version, endian, user, count = struct.unpack_from('<IBII', raw, cursor)
    assert (version, endian, user) == (0x14020007, 1, 12)
    count_offset = cursor + 9
    cursor += 13
    stream, = struct.unpack_from('<I', raw, cursor)
    cursor += 4
    assert stream == 100 and 0 < count < 4096
    for _ in range(3):
        size = raw[cursor]
        cursor += 1 + size
    prefix = raw[:cursor]
    type_count, = struct.unpack_from('<H', raw, cursor)
    cursor += 2
    assert 0 < type_count < 1024
    types = []
    for _ in range(type_count):
        size, = struct.unpack_from('<I', raw, cursor)
        cursor += 4
        assert 0 < size <= 256
        types.append(raw[cursor:cursor + size].decode('ascii'))
        cursor += size
    indices = struct.unpack_from('<' + 'H' * count, raw, cursor)
    cursor += 2 * count
    sizes = struct.unpack_from('<' + 'I' * count, raw, cursor)
    cursor += 4 * count
    string_count, maximum = struct.unpack_from('<II', raw, cursor)
    cursor += 8
    assert string_count < 8192 and maximum < 1048576
    strings = []
    for _ in range(string_count):
        size, = struct.unpack_from('<I', raw, cursor)
        cursor += 4
        assert size <= maximum
        strings.append(raw[cursor:cursor + size].decode('utf-8'))
        cursor += size
    groups, = struct.unpack_from('<I', raw, cursor)
    cursor += 4
    assert groups == 0
    blocks = []
    for index, size in zip(indices, sizes):
        assert index < len(types) and cursor + size <= len(raw)
        blocks.append((types[index], raw[cursor:cursor + size]))
        cursor += size
    roots_count, = struct.unpack_from('<I', raw, cursor)
    cursor += 4
    roots = struct.unpack_from('<' + 'i' * roots_count, raw, cursor)
    cursor += 4 * roots_count
    assert cursor == len(raw) and all(0 <= root < count for root in roots)
    return dict(prefix=prefix, count_offset=count_offset, blocks=blocks, strings=strings, roots=roots)


def u32(value: int) -> bytes:
    return struct.pack('<I', value)


def assemble(source: dict, blocks: list[tuple[str, bytes]]) -> bytes:
    prefix = bytearray(source['prefix'])
    struct.pack_into('<I', prefix, source['count_offset'], len(blocks))
    types = [name for name, _ in blocks]
    names = ['Mesh_NIF_Statue_Root', 'Mesh_NIF_Statue']
    result = bytearray(prefix)
    result += struct.pack('<H', len(types))
    for name in types:
        text = name.encode('ascii')
        result += u32(len(text)) + text
    result += struct.pack('<' + 'H' * len(blocks), *range(len(blocks)))
    result += struct.pack('<' + 'I' * len(blocks), *(len(data) for _, data in blocks))
    result += u32(len(names)) + u32(max(len(name) for name in names))
    for name in names:
        text = name.encode('ascii')
        result += u32(len(text)) + text
    result += u32(0)
    for _, block in blocks:
        result += block
    result += u32(1) + struct.pack('<i', 0)
    return bytes(result)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', required=True)
    parser.add_argument('--pbr', action='store_true', help='Use explicit original diffuse/normal references and PBR; geometry is unchanged')
    args = parser.parse_args()
    assert re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,47}', args.run)
    raw = SOURCE.read_bytes()
    assert hashlib.sha256(raw).hexdigest() == SOURCE_SHA, 'source changed; inspect before extracting'
    source = read_nif(raw)
    blocks = source['blocks']
    assert [blocks[i][0] for i in (20, 26, 27, 28)] == ['NiNode', 'BSTriShape', 'BSLightingShaderProperty', 'BSShaderTextureSet']
    node = bytearray(blocks[20][1])
    shape = bytearray(blocks[26][1])
    material = bytearray(blocks[27][1])
    assert len(node) == 84 and len(shape) == 1290144 and len(material) == 100
    assert struct.unpack_from('<Ii', node, 4) == (0, -1)
    assert struct.unpack_from('<Iii', node, 72) == (1, 26, 0)
    assert struct.unpack_from('<Ii', shape, 4) == (0, -1)
    assert struct.unpack_from('<iii', shape, 88) == (-1, 27, -1)
    assert struct.unpack_from('<IIi', material, 4) == (0xFFFFFFFF, 0, -1)
    assert struct.unpack_from('<I', material, 40)[0] == 28
    struct.pack_into('<I', node, 0, 0)
    struct.pack_into('<i', node, 68, -1)  # no Havok collision subtree
    struct.pack_into('<i', node, 76, 1)
    struct.pack_into('<I', shape, 0, 1)
    struct.pack_into('<i', shape, 68, -1)
    struct.pack_into('<i', shape, 92, 2)
    descriptor, = struct.unpack_from('<Q', shape, 100)
    assert descriptor == 0x1B00000650407
    # The SSE payload already contains float32 XYZ plus bitangent-X. Declare that
    # standard precision flag explicitly so the generic descriptor decoder agrees.
    struct.pack_into('<Q', shape, 100, descriptor | (1024 << 44))
    repaired = []
    def unit(vector):
        length = math.sqrt(sum(value * value for value in vector))
        assert length > 0 and math.isfinite(length)
        return [value / length for value in vector]
    def cross(a, b):
        return [a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]]
    def unorm(value):
        return max(0, min(255, round((value + 1) * 127.5)))
    for vertex in range(32670):
        start = 116 + vertex * 28
        normal = unit([shape[start + 20 + k] / 127.5 - 1 for k in range(3)])
        packed = unit([shape[start + 24 + k] / 127.5 - 1 for k in range(3)])
        split = unit([struct.unpack_from('<f', shape, start + 12)[0], shape[start + 23] / 127.5 - 1, shape[start + 27] / 127.5 - 1])
        projection = sum(a*b for a,b in zip(normal, split))
        handedness = sum(a*b for a,b in zip(cross(normal, split), packed))
        if abs(projection) > .05 or abs(handedness) < .5:
            split = unit([a - projection*b for a,b in zip(split, normal)])
            packed = [value * (-1 if handedness < 0 else 1) for value in cross(normal, split)]
            struct.pack_into('<f', shape, start + 12, split[0])
            shape[start + 23] = unorm(split[1])
            shape[start + 27] = unorm(split[2])
            for k in range(3): shape[start + 24 + k] = unorm(packed[k])
            repaired.append(vertex)
        assert shape[start:start + 12] == blocks[26][1][start:start + 12]
        assert shape[start + 16:start + 23] == blocks[26][1][start + 16:start + 23]
    assert repaired == [14105, 18964, 24193], 'unexpected source-frame repair scope'
    struct.pack_into('<I', material, 40, 3)
    textures = u32(9) + u32(0) * 9  # valid empty set: explicit INI mapping owns constants and any texture references
    result = assemble(source, [('NiNode', bytes(node)), ('BSTriShape', bytes(shape)),
                               ('BSLightingShaderProperty', bytes(material)), ('BSShaderTextureSet', textures)])
    parsed = read_nif(result)
    assert parsed['roots'] == (0,) and len(parsed['blocks']) == 4
    assert parsed['blocks'][1][1][116 + 32670*28:] == blocks[26][1][116 + 32670*28:], 'triangle indices must remain unchanged'
    output = ROOT / 'CommunityShaders/build/ALL/mesh-nif-smoke-test' / args.run
    output.mkdir(parents=True, exist_ok=False)
    data = output / 'Data'
    model = data / 'meshes/gpuparticles/tests/magestatue_static.nif'
    model.parent.mkdir(parents=True)
    model.write_bytes(result)
    ini = data / 'SKSE/Plugins/GPUParticles/Emitters/000_mesh_smoke_test.ini'
    ini.parent.mkdir(parents=True)
    preset = '000_mesh_smoke_test.ini.pbr-example' if args.pbr else '000_mesh_smoke_test.ini'
    shutil.copyfile(ROOT / 'examples/mesh-nif-smoke-test' / preset, ini)
    references = []
    if args.pbr:
        native = blocks[28][1]
        assert struct.unpack_from('<I', native)[0] == 9
        cursor = 4
        for _ in range(9):
            length, = struct.unpack_from('<I', native, cursor)
            cursor += 4
            assert cursor + length <= len(native)
            path = native[cursor:cursor + length].decode('utf-8').replace('\\', '/')
            cursor += length
            if path:
                references.append(path)
        assert cursor == len(native)
        assert references == ['textures/architecture/winterhold/magestatue_d.dds', 'textures/architecture/winterhold/magestatue_n.dds']
        assert all(path in ini.read_text(encoding='utf-8') for path in references)
    report = dict(source=str(SOURCE), sourceSha256=SOURCE_SHA, sourceUnchanged=hashlib.sha256(SOURCE.read_bytes()).hexdigest() == SOURCE_SHA,
                  output=str(model), outputSha256=hashlib.sha256(result).hexdigest(), blocks=[name for name, _ in parsed['blocks']],
                  vertices=32670, triangles=62544, positionsUVNormalsIndicesUnchanged=True, repairedTangentFrames=repaired,
                  removed='animation/controllers; native fire/frost/shock particle systems; behavior graph; collision; native texture-set dependencies',
                  materialMode='PBR' if args.pbr else 'Unlit', textureReferences=references,
                  textureDelivery='References only; DDS must resolve through the game resource system' if args.pbr else 'No DDS dependency',
                  boundary='Block-table/static-subtree extraction only. Real BSModelDB Demand, texture loading, game lighting/facing and performance not tested. No deployment.')
    (output / 'extraction.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
