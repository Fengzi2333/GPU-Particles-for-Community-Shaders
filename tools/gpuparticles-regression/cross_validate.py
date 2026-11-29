"""Run only worker-owned CPU/FXC probes; never builds, prepares or deploys the mod."""
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
from legacy_regression_runtime import output_directory
import os
OUTPUT = output_directory(ROOT / "CommunityShaders/build/ALL/cross-billboard-20261111/worker")
OUTPUT.mkdir(parents=True, exist_ok=True)
FXC = Path(r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe")
SHADERS = ROOT / "CommunityShaders/features/GPUParticles/Shaders"
results = []


def run(name, command):
    process = subprocess.run([str(arg) for arg in command], cwd=ROOT, capture_output=True)
    text = process.stdout.decode("utf-8", errors="replace") + process.stderr.decode("utf-8", errors="replace")
    (OUTPUT / (name + ".log")).write_text(text, encoding="utf-8")
    results.append({"name": name, "command": [str(arg) for arg in command], "exit": process.returncode, "log": str(OUTPUT / (name + ".log"))})
    print(f"{name}_EXIT={process.returncode}")
    return process.returncode


if os.environ.get('GPUPARTICLES_LEGACY_OUTPUT_ROOT'):
    code = run('cross_cpu_compile', ['cl.exe', '/nologo', '/std:c++latest', '/EHsc', '/W4', '/WX', ROOT / 'tools/gpuparticles-regression/cross_cpu.cpp', '/Fe:' + str(OUTPUT / 'cross_cpu.exe'), '/Fo:' + str(OUTPUT / 'cross_cpu.obj')])
    if code == 0:
        run('cross_cpu', [OUTPUT / 'cross_cpu.exe'])
else:
    run("cross_cpu", [ROOT / "tools/gpuparticles-regression/cross_cpu.bat"])
for name, stage, profile, extra in [
    ("normal", "RenderVS", "vs_5_0", []),
    ("sorted", "RenderVS", "vs_5_0", ["/D", "GPUPARTICLES_SORTED_LIST=1"]),
    ("culled", "RenderVS", "vs_5_0", ["/D", "GPUPARTICLES_VISIBLE_LIST=1"]),
    ("emit", "EmitCS", "cs_5_0", []),
    ("simulate", "SimulateCS", "cs_5_0", []),
]:
    # Match the repository FXC gate; known baseline Emit X4000 diagnostics are retained in its log.
    run("cross_" + name, [FXC, "/nologo", "/T", profile, "/E", "main", "/D", "GPUPARTICLES_CROSS_BILLBOARD=1", *extra,
        "/I", SHADERS, "/I", ROOT / "CommunityShaders/build/ALL/aio/Shaders", "/Fo", OUTPUT / ("cross_" + name + ".bin"), SHADERS / "GPUParticles" / (stage + ".hlsl")])
(OUTPUT / "tests.json").write_text(json.dumps({"results": results, "passed": all(item["exit"] == 0 for item in results)}, indent=2), encoding="utf-8")
sys.exit(0 if all(item["exit"] == 0 for item in results) else 1)
