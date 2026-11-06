import pathlib
import struct
import sys
import tempfile
import unittest

import numpy as np
import openvdb as vdb

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import convert_vdb as converter


class ConversionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)

    def grid(self, values=None):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        matrix = [[0, 2, 0, 0], [-3, 0, 0, 0], [0, 0, 4, 0], [11, 22, 33, 1]]
        grid.transform = vdb.createLinearTransform(matrix)
        values = np.arange(1, 25, dtype=np.float32).reshape((2, 3, 4)) / 7 if values is None else values
        grid.copyFromArray(values, ijk=(-2, 5, -7))
        return grid, values, matrix

    def convert(self, grid):
        source = self.root / 'cloud.vdb'
        output = self.root / 'cloud.vdb.gpvol'
        vdb.write(str(source), grids=[grid])
        converter.convert(source, output)
        return output.read_bytes()

    def test_layout_transform_xfast_half_bounds(self):
        grid, values, matrix = self.grid()
        raw = self.convert(grid)
        self.assertEqual(raw[:8], b'GPVOL\0\0\0')
        self.assertEqual(struct.unpack_from('<4I', raw, 8), (1, 128, 1, 0))
        self.assertEqual(struct.unpack_from('<3I3iQ', raw, 24), (2, 3, 4, -2, 5, -7, 48))
        np.testing.assert_array_equal(np.array(struct.unpack_from('<16f', raw, 56)).reshape(4, 4), matrix)
        np.testing.assert_array_equal(np.frombuffer(raw[128:], dtype='<f2'), values.flatten(order='F').astype('<f2'))
        self.assertEqual(raw[120:128], bytes(8))
        self.assertEqual(len(raw), 176)
        # Half-voxel bounds in original index space; translation is not baked away.
        self.assertEqual(tuple(np.array((-2, 5, -7)) - .5), (-2.5, 4.5, -7.5))
        self.assertEqual(tuple(np.array((-2, 5, -7)) + (2, 3, 4) - .5), (-.5, 7.5, -3.5))

    def test_invalid_density(self):
        for value in (-1, float('nan'), float('inf'), 65520):
            with self.subTest(value=value):
                grid, _, _ = self.grid(np.full((2, 3, 4), value, dtype=np.float32))
                with self.assertRaisesRegex(ValueError, 'density'):
                    self.convert(grid)

    def test_empty(self):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        with self.assertRaisesRegex(ValueError, 'empty'):
            self.convert(grid)

    def test_dimension_budget(self):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        access = grid.getAccessor()
        access.setValueOn((0, 0, 0), 1)
        access.setValueOn((2048, 0, 0), 1)
        with self.assertRaisesRegex(ValueError, 'dimension'):
            self.convert(grid)
        with self.assertRaisesRegex(ValueError, 'budget'):
            converter.gpu_bytes((512, 512, 512))
        self.assertEqual(converter.gpu_bytes((512, 512, 256)), 128 * 1024 * 1024)

    def test_invalid_transform(self):
        for matrix in ([0.] * 16, [float('nan')] + [0.] * 15):
            with self.assertRaisesRegex(ValueError, 'transform'):
                converter.validate_transform(matrix)

    def test_background(self):
        grid = vdb.FloatGrid(1.0)
        grid.name = 'density'
        grid.getAccessor().setValueOn((0, 0, 0), 1)
        with self.assertRaisesRegex(ValueError, 'background'):
            self.convert(grid)

    def test_wrong_type(self):
        grid = vdb.BoolGrid()
        grid.name = 'density'
        with self.assertRaisesRegex(ValueError, 'FloatGrid'):
            self.convert(grid)

    def test_source_not_overwritten(self):
        grid, _, _ = self.grid()
        source = self.root / 'cloud.vdb'
        vdb.write(str(source), grids=[grid])
        before = source.read_bytes()
        with self.assertRaisesRegex(ValueError, 'overwrite'):
            converter.convert(source, source)
        self.assertEqual(source.read_bytes(), before)

    def test_inactive_inside_bbox_preserved(self):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        access = grid.getAccessor()
        access.setValueOn((0, 0, 0), 2)
        access.setValueOn((2, 0, 0), 4)
        access.setValueOff((1, 0, 0), 3)
        raw = self.convert(grid)
        np.testing.assert_array_equal(np.frombuffer(raw[128:], dtype='<f2'), [2, 3, 4])

    def outside_grid(self, value):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        access = grid.getAccessor()
        access.setValueOn((0, 0, 0), 2)
        access.setValueOff((10, 0, 0), value)
        return grid

    def test_outside_inactive_positive(self):
        raw = self.convert(self.outside_grid(3))
        self.assertEqual(struct.unpack_from('<3I', raw, 24), (11, 1, 1))
        np.testing.assert_array_equal(np.frombuffer(raw[128:], dtype='<f2'), [2] + [0] * 9 + [3])

    def test_outside_inactive_negative(self):
        with self.assertRaisesRegex(ValueError, 'density'):
            self.convert(self.outside_grid(-1))

    def test_outside_inactive_nan(self):
        with self.assertRaisesRegex(ValueError, 'density'):
            self.convert(self.outside_grid(float('nan')))

    def test_outside_inactive_inf(self):
        with self.assertRaisesRegex(ValueError, 'density'):
            self.convert(self.outside_grid(float('inf')))

    def test_inactive_tiles(self):
        for value in (3, -1, float('nan'), float('inf')):
            with self.subTest(value=value):
                grid = self.outside_grid(0)
                grid.fill((16, 0, 0), (23, 7, 7), value, active=False)
                self.assertTrue(any(item.count > 1 and item.value != 0 for item in grid.citerOffValues()))
                if value == 3:
                    raw = self.convert(grid)
                    self.assertEqual(struct.unpack_from('<3I', raw, 24), (24, 8, 8))
                    values = np.frombuffer(raw[128:], dtype='<f2').reshape((24, 8, 8), order='F')
                    np.testing.assert_array_equal(values[16:24], np.full((8, 8, 8), 3))
                else:
                    with self.assertRaisesRegex(ValueError, 'density'):
                        self.convert(grid)

    def test_inactive_only_and_allzero(self):
        grid = vdb.FloatGrid()
        grid.name = 'density'
        grid.getAccessor().setValueOff((-10, 3, 4), 3)
        raw = self.convert(grid)
        self.assertEqual(struct.unpack_from('<3I3i', raw, 24), (1, 1, 1, -10, 3, 4))
        grid.getAccessor().setValueOff((-10, 3, 4), 0)
        grid.getAccessor().setValueOn((0, 0, 0), 0)
        with self.assertRaisesRegex(ValueError, 'empty'):
            self.convert(grid)

    def test_inactive_bounds_rechecked_against_limits(self):
        grid = self.outside_grid(0)
        grid.getAccessor().setValueOff((2048, 0, 0), 1)
        with self.assertRaisesRegex(ValueError, 'dimension'):
            self.convert(grid)
        grid = self.outside_grid(0)
        grid.getAccessor().setValueOff((511, 511, 256), 1)
        with self.assertRaisesRegex(ValueError, 'budget'):
            self.convert(grid)

    def test_large_translation_rejected(self):
        for translation in (1e12, float(2 ** 40)):
            with self.subTest(translation=translation):
                grid = self.outside_grid(0)
                transform = vdb.createLinearTransform(.001)
                transform.postTranslate((translation, 0, 0))
                grid.transform = transform
                with self.assertRaisesRegex(ValueError, 'transform.*precision'):
                    self.convert(grid)

    def test_large_translation_linear_extraction(self):
        transform = vdb.createLinearTransform(.001)
        transform.postTranslate((1e12, 0, 0))
        # postTranslate itself reconstructs and loses scale bits on OpenVDB 13.2.
        # Reject before extracting rather than exporting the corrupted .0009765625.
        with self.assertRaisesRegex(ValueError, 'transform.*precision'):
            converter._source_matrix(transform)
        self.assertEqual(transform.indexToWorld((0, 0, 0)), (1e12, 0, 0))
        self.assertEqual(transform.voxelSize(), (.001, .001, .001))

    def test_float32_translation_encoding_error(self):
        grid = self.outside_grid(0)
        transform = vdb.createLinearTransform(.001)
        transform.postTranslate((123.456789, 0, 0))
        grid.transform = transform
        with self.assertRaisesRegex(ValueError, 'transform.*precision'):
            self.convert(grid)

    def test_small_voxel_translation_and_shear_preserved(self):
        grid, _, _ = self.grid()
        matrix = [[.001, .0002, 0, 0], [0, .002, .0001, 0], [.0001, 0, .003, 0], [.25, -.5, .75, 1]]
        grid.transform = vdb.createLinearTransform(matrix)
        raw = self.convert(grid)
        np.testing.assert_array_equal(np.array(struct.unpack_from('<16f', raw, 56)).reshape(4, 4), np.array(matrix, dtype=np.float32))

    def test_missing_density(self):
        grid = vdb.FloatGrid()
        grid.name = 'other'
        with self.assertRaisesRegex(ValueError, 'density'):
            self.convert(grid)


if __name__ == '__main__':
    unittest.main()
