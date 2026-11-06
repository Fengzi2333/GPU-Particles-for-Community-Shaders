"""Produce the synthetic converter output consumed by the production C++ probe."""
import pathlib
import sys

import openvdb as vdb

from convert_vdb import convert
from test_convert_vdb import ConversionTests

root = pathlib.Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
grid, _, _ = ConversionTests().grid()
source = root / 'converted.vdb'
vdb.write(str(source), grids=[grid])
print(convert(source))
