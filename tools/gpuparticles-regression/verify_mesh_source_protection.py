"""Compare Mesh changes to the real pre-Mesh dirty snapshot, never to HEAD.

Hash protection proves file identity only; it does not replace shader behavior tests.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
EVIDENCE = ROOT / "CommunityShaders/build/ALL/mesh-20261114"
# Deliberate existing-file edits. New Mesh-owned files are not in the baseline.
AUTHORIZED = {
    "CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini",
    "CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl",
    "CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl",
    "CommunityShaders/features/GPUParticles/Shaders/GPUParticles/PointLighting.hlsli",
    "CommunityShaders/src/Features/GPUParticles.h",
    "CommunityShaders/src/Features/GPUParticles.cpp",
    "CommunityShaders/src/Features/DynamicCubemaps.h",
    "CommunityShaders/src/Features/DynamicCubemaps.cpp",
    # Scoped post-FX backup surrounds the actual particle draw. Preserve its
    # captured VS/PS/CS class instances; no unrelated FullStateBackup refactor.
    "CommunityShaders/src/Features/Effects11/D3D11StateBackup.h",
    "docs/design/mesh-particles.md",
    "docs/README.md",
    "docs/PLAN.md",
    "tools/cs-check-shaders.bat",
    "tools/cs-build-aio.bat",
    "tools/cs-build-gpuparticles-addon.bat",
}
AUTHORIZED.add("CommunityShaders/src/Features/GPUParticlesPointLighting.h")
# Narrow shared snapshot extension: Mesh demand and pre-allocation/retirement
# accounting. This grants no quality verdict and no shader/producer algorithm edits.
AUTHORIZED.update("CommunityShaders/src/Features/" + name for name in (
    "ParticleShadowRuntime.h", "ParticleShadowRuntimeImplementation.h",
    "ParticleShadowAtlasSnapshot.h",
))
# Explicit legacy harness adaptation scope. This exemption is identity accounting,
# not a quality verdict: original assertion retention has a separate review.
AUTHORIZED.update("tools/gpuparticles-regression/" + name for name in (
    "particle_frame_lifecycle_probe.cpp", "emitter_reload_probe.cpp",
    "particle_shader_retry_probe.cpp", "volume_diagnostics_probe.cpp",
    "particle_lighting_point_execution_probe.cpp", "run_all_regressions.ps1",
    "run_transmittance_scattering_probe.ps1", "run_transmittance_consumer_probe.ps1",
    "run_transmittance_surface_probe.ps1", "transmittance_surface_probe_negative.ps1",
    "run_transmittance_inputs_probe.ps1", "run_transmittance_production_probe.ps1",
    "run_particle_frame_lifecycle_probe.ps1", "run_emitter_reload_probe.ps1",
    "run_emission_freelist_probe.ps1", "run_volume_diagnostics_probe.ps1",
    "run_volume_camera_probe.ps1", "run_volume_integration_probe.ps1",
    "run_volume_asset_probe.ps1", "run_volume_draw_probe.ps1",
    "run_volume_sample_color_probe.ps1", "run_material_inputs_draw_probe.ps1",
    "run_material_inputs_probe.ps1", "run_material_inputs_texture_probe.ps1",
    "run_particle_shader_runtime_probe.ps1", "run_particle_shader_retry_probe.ps1",
    "run_particle_lighting_frame_probe.ps1", "run_particle_lighting_sources_probe.ps1",
    "run_particle_lighting_point_execution_probe.ps1", "run_particle_lighting_material_probe.ps1",
    "run_l3b_probe.ps1", "run_l3a_lighting_probe.ps1", "run_lighting_probe.ps1",
    "run_material_diagnostics_probe.ps1", "run_colour_source_probe.ps1",
    "run_shadow_camera_probe.ps1", "run_shadow_diagnostic_probe.ps1",
    "run_utility_shadow_probe.ps1", "run_shadow_sampler_probe.ps1",
    "run_downsample_shadow_probe.ps1", "run_utility_probe_sample_probe.ps1",
    "run_shadow_anchor_decision_probe.ps1", "run_l3b_shadow_diagnostics_probe.ps1",
    "run_l3b_exception_probe.ps1", "run_l3b_boundary_probe.ps1",
    "run_l3b_write_trace_probe.ps1", "run_l3b_shadow_production_probe.ps1",
    "run_l3b_atlas_snapshot_probe.ps1", "run_l3b_shadow_hook_probe.ps1",
    "run_l3b_frozen_consumer_probe.ps1", "run_l3b_runtime_diagnostics_probe.ps1",
    "transmittance_scattering_probe_cpu.ps1", "transmittance_scattering_probe_negative.ps1",
    "transmittance_scattering_probe_fix_suite.ps1", "transmittance_scattering_probe_fix.ps1",
    "transmittance_scattering_probe_dispatch.ps1", "cross_validate.py",
    "cross_fix1_run.py", "cross_fix1_fixture.cpp", "ribbon_producer_runtime.ps1",
    "ribbon_producer_runtime.cpp", "ribbon_producer_bindings.ps1",
    "ribbon_consumer_runtime.ps1", "ribbon_consumer_runtime.py",
    "ribbon_reload_probe.ps1", "ribbon_reload_probe.py", "ribbon_reload_probe.cpp",
    "ribbon_full_reload.py", "ribbon_full_reload.cpp", "l3b_atlas_snapshot_probe.cpp",
    # Explicit final legacy fixture repairs. Independent oracle/negative-control
    # review is a separate gate; exemption does not approve changed expectations.
    "l3b_runtime_diagnostics_probe.cpp", "transmittance_consumer_probe.cpp",
    "transmittance_production_probe.cpp", "transmittance_scattering_probe.cpp",
    "transmittance_surface_probe.cpp",
))
TEXT = {".h", ".cpp", ".ini", ".bat", ".md", ".hlsl", ".hlsli", ".ps1", ".py", ".json", ".txt", ".cmake"}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--label", required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", args.label):
        parser.error("simple new label required")
    output = EVIDENCE / "source-protection01" / args.label
    output.mkdir(parents=True, exist_ok=False)
    manifest_path = EVIDENCE / "baseline-manifest.json"
    manifest_bytes = manifest_path.read_bytes()
    manifest = json.loads(manifest_bytes)
    rows, failures = [], []
    for entry in manifest["files"]:
        relative = entry["path"].replace("\\", "/")
        if relative.startswith("CommunityShaders/build/"):
            rows.append({"path": relative, "status": "generated_not_source"})
            continue
        path = ROOT / relative
        if not path.is_file():
            failures.append(f"MISSING: {relative}")
            rows.append({"path": relative, "status": "missing"})
            continue
        data = path.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        changed = sha != entry["sha256"].lower()
        status = "authorized_changed" if changed and relative in AUTHORIZED else "protected_unchanged"
        if changed and relative not in AUTHORIZED:
            failures.append(f"UNAUTHORIZED_CHANGED: {relative}")
            status = "unexpected_changed"
        if relative in AUTHORIZED and path.suffix.lower() in TEXT:
            crlf, lf = data.count(b"\r\n"), data.count(b"\n")
            old_crlf, old_lf = entry["crlf"], entry["lf"]
            if old_lf and old_crlf == old_lf and crlf != lf:
                failures.append(f"CRLF_DRIFT: {relative}")
            if old_lf and old_crlf == 0 and crlf:
                failures.append(f"LF_DRIFT: {relative}")
        rows.append({"path": relative, "status": status, "baseline_sha256": entry["sha256"], "current_sha256": sha, "bytes": len(data)})
    counts = {status: sum(row["status"] == status for row in rows) for status in sorted({row["status"] for row in rows})}
    report = {
        "comparison": "actual pre-Mesh dirty snapshot; not HEAD",
        "baseline_manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
        "authorized_existing_files": sorted(AUTHORIZED),
        "counts": counts, "failures": failures, "files": rows,
        "limitations": "Hash identity and newline style only; no behavior, new-file correctness or package acceptance claim.",
    }
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(counts, sort_keys=True))
    for failure in failures:
        print(failure, file=sys.stderr)
    print("MESH_SOURCE_PROTECTION=" + ("FAIL" if failures else "PASS"))
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
