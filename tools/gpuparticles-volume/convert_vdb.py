"""Offline static density conversion. Source units are preserved, never Skyrim units.

GPVOL v1: little endian, 128-byte header followed by raw x-fast R16_FLOAT.
Offsets: 0 magic[8]='GPVOL\\0\\0\\0'; 8 version u32=1; 12 headerBytes u32=128;
16 format u32=1 (R16_FLOAT); 20 flags u32=0; 24 dimensions[3] u32;
36 indexMinimum[3] i32; 48 payloadBytes u64; 56 indexToWorld[16] f32;
120 reserved[8]=0. No compression, checksum, mipmaps or implicit scaling.
Matrix is row-vector row-major, retains ORIGINAL (not cropped) index space.
Exported centers span [indexMinimum, indexMinimum+dimensions-1]; box edges
span [indexMinimum-0.5, indexMinimum+dimensions-0.5]. Transform all eight corners
for a world box. The box includes active bounds AND every positive inactive
tile/voxel. Zero background never expands it. All-zero density is rejected.
Float32 encoding error at box corners must be <= 0.001 of the smallest source
voxel singular value; coordinate float32 spacing must be <= 1/8 of that value.
Unsupported precision is rejected, never silently rebased or rescaled.
"""
import argparse
import hashlib
import itertools
import math
import pathlib
import struct

import numpy as np
import openvdb as vdb

BUDGET_BYTES = 128 * 1024 * 1024


def gpu_bytes(dimensions):
    if len(dimensions) != 3 or any(d <= 0 or d > 2048 for d in dimensions):
        raise ValueError('dimension must be in [1, 2048]')
    size = int(dimensions[0]) * int(dimensions[1]) * int(dimensions[2]) * 2
    if size > BUDGET_BYTES:
        raise ValueError('volume exceeds 128 MiB GPU budget; no downsampling permitted')
    return size


def validate_transform(matrix):
    matrix = np.asarray(matrix, dtype=np.float64).reshape(4, 4)
    if (not np.isfinite(matrix).all() or not np.array_equal(matrix[:, 3], [0, 0, 0, 1])
            or np.linalg.det(matrix[:3, :3]) == 0):
        raise ValueError('transform must be finite, affine and non-singular')
    with np.errstate(over='ignore', invalid='ignore'):
        packed = matrix.astype('<f4')
    if not np.isfinite(packed).all() or np.linalg.det(packed[:3, :3].astype(np.float64)) == 0:
        raise ValueError('transform is not representable as non-singular float32')
    return packed


def _density_bounds(grid):
    """Keep active bounds and union all positive inactive tiles/voxels, read-only."""
    if grid.background != 0:
        raise ValueError('density background must be zero')
    if grid.activeVoxelCount():
        minimum, maximum = map(list, grid.evalActiveVoxelBoundingBox())
    else:
        minimum = maximum = None
    for item in grid.citerOffValues():
        value = item.value
        if value == 0:
            continue  # Includes implicit zero-background tiles, regardless of their size.
        if not math.isfinite(value) or value < 0:
            raise ValueError('inactive density must be finite and nonnegative')
        if minimum is None:
            minimum, maximum = list(item.min), list(item.max)
        else:
            minimum = [min(minimum[i], item.min[i]) for i in range(3)]
            maximum = [max(maximum[i], item.max[i]) for i in range(3)]
    if minimum is None:
        raise ValueError('empty density grid (all zero)')
    return tuple(minimum), tuple(maximum)


def _source_matrix(transform):
    if not transform.isLinear:
        raise ValueError('transform must be affine')
    origin = np.asarray(transform.indexToWorld((0, 0, 0)), dtype=np.float64)
    source_sizes = np.asarray(transform.voxelSize(), dtype=np.float64)
    resolution = np.min(source_sizes)
    if not np.isfinite(origin).all() or not np.isfinite(source_sizes).all() or resolution <= 0:
        raise ValueError('transform must have finite origin and positive voxel resolution')
    with np.errstate(over='ignore', invalid='ignore'):
        encoded_origin = origin.astype(np.float32)
        spacing = np.spacing(np.abs(encoded_origin)).astype(np.float64)
        encoding_error = np.linalg.norm(encoded_origin.astype(np.float64) - origin)
    # OpenVDB postTranslate may itself rebuild an affine matrix from transformed
    # basis points. Reject unrepresentable offsets BEFORE invoking that API.
    if (not np.isfinite(spacing).all() or not np.isfinite(encoding_error)
            or encoding_error > .001 * resolution or np.max(spacing) > resolution / 8):
        raise ValueError('transform float32 precision insufficient for source voxel resolution')
    # Do NOT subtract transformed basis positions from a huge translated origin:
    # that destroys voxel-scale bits in double before even encoding float32.
    linear = transform.deepCopy()
    linear.postTranslate(tuple(-origin))
    matrix = np.eye(4, dtype=np.float64)
    matrix[3, :3] = origin
    for i in range(3):
        basis = [0, 0, 0]
        basis[i] = 1
        matrix[i, :3] = linear.indexToWorld(tuple(basis))
    if not np.allclose(np.linalg.norm(matrix[:3, :3], axis=1), source_sizes, rtol=1e-9, atol=0):
        raise ValueError('transform linear extraction lost source voxel precision')
    return matrix


def _validate_transform_precision(matrix, packed, minimum, maximum):
    # Smallest singular value is conservative for rotated, anisotropic and sheared voxels.
    voxel_resolution = np.linalg.svd(matrix[:3, :3], compute_uv=False)[-1]
    corners = np.array([(*corner, 1) for corner in itertools.product(
        *[(minimum[i] - .5, maximum[i] + .5) for i in range(3)])])
    error = np.max(np.linalg.norm(corners @ (packed.astype(np.float64) - matrix), axis=1))
    world = (corners @ matrix)[:, :3]
    with np.errstate(over='ignore', invalid='ignore'):
        coordinates = np.abs(world).astype(np.float32)
        spacing = np.nextafter(coordinates, np.float32(np.inf)).astype(np.float64) - coordinates
    if (not np.isfinite(error) or error > .001 * voxel_resolution
            or not np.isfinite(spacing).all() or np.max(spacing) > voxel_resolution / 8):
        raise ValueError('transform float32 precision insufficient for source voxel resolution')


def convert(source, output=None):
    """Convert exactly one named density FloatGrid, reject unsupported data."""
    source = pathlib.Path(source)
    output = pathlib.Path(str(source) + '.gpvol') if output is None else pathlib.Path(output)
    if source.resolve() == output.resolve():
        raise ValueError('output must not overwrite source')
    grids, _ = vdb.readAll(str(source))
    matches = [g for g in grids if g.name == 'density']
    if len(matches) != 1 or not isinstance(matches[0], vdb.FloatGrid):
        raise ValueError('expected exactly one density FloatGrid')
    grid = matches[0]
    minimum, maximum = _density_bounds(grid)
    dimensions = tuple(int(maximum[i]) - int(minimum[i]) + 1 for i in range(3))
    payload_bytes = gpu_bytes(dimensions)
    source_matrix = _source_matrix(grid.transform)
    matrix = validate_transform(source_matrix)
    _validate_transform_precision(source_matrix, matrix, minimum, maximum)
    values = np.empty(dimensions, dtype=np.float32)
    grid.copyToArray(values, ijk=minimum)
    if not np.isfinite(values).all() or np.any(values < 0):
        raise ValueError('density must be finite and nonnegative')
    if not np.any(values > 0):
        raise ValueError('empty density grid (all zero)')
    with np.errstate(over='ignore', invalid='ignore'):
        half = values.astype('<f2')
    if not np.isfinite(half).all():
        raise ValueError('density overflows R16_FLOAT')
    header = struct.pack('<8s4I3I3iQ16f8x', b'GPVOL\0\0\0', 1, 128, 1, 0,
                         *dimensions, *minimum, payload_bytes, *matrix.flat)
    output.parent.mkdir(parents=True, exist_ok=True)
    # Validate everything before opening destination; no partially valid cache on validation failure.
    with output.open('wb') as file:
        file.write(header)
        file.write(half.tobytes(order='F'))
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=pathlib.Path)
    parser.add_argument('--output', type=pathlib.Path)
    args = parser.parse_args()
    before = hashlib.sha256(args.source.read_bytes()).hexdigest()
    output = convert(args.source, args.output)
    after = hashlib.sha256(args.source.read_bytes()).hexdigest()
    if before != after:
        raise RuntimeError('source changed during conversion')
    print(f'CACHE={output}\nCACHE_BYTES={output.stat().st_size}\nSOURCE_SHA256_BEFORE={before}\nSOURCE_SHA256_AFTER={after}')


if __name__ == '__main__':
    main()
