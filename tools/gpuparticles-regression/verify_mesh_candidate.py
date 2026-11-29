"""Validate a built Mesh addon against current source and AIO bytes; never deploy."""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "CommunityShaders/build/ALL"
SOURCE = ROOT / "CommunityShaders"


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--label", required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}", args.label):
        parser.error("simple fresh evidence label required")
    output = BUILD / "mesh-20261114/candidate-validation01" / args.label
    output.mkdir(parents=True, exist_ok=False)
    addon = BUILD / "gpuparticles-addon"
    aio = BUILD / "aio"
    rows: list[dict] = []
    failures: list[str] = []

    def compare(relative: str, source: Path, required: bool = True) -> None:
        paths = {"source": source, "aio": aio / relative, "addon": addon / relative}
        missing = [role for role, path in paths.items() if not path.is_file()]
        if missing and not required:
            return
        row = {"path": relative, "files": {key: str(path) for key, path in paths.items()}}
        if missing:
            failures.append(f"{relative}: missing {','.join(missing)}")
            row["missing"] = missing
        else:
            hashes = {role: digest(path) for role, path in paths.items()}
            row["sha256"] = hashes
            row["bytes"] = source.stat().st_size
            if len(set(hashes.values())) != 1:
                failures.append(f"{relative}: source/AIO/addon byte mismatch")
        rows.append(row)

    compare("SKSE/Plugins/CommunityShaders.dll", BUILD / "Release/CommunityShaders.dll")
    for source in sorted((SOURCE / "features/GPUParticles/Shaders").rglob("*")):
        if source.is_file():
            relative = source.relative_to(SOURCE / "features/GPUParticles/Shaders")
            compare("Shaders/" + relative.as_posix(), source)
    compare("Shaders/Common/SurfaceMetallicRoughness.hlsli", SOURCE / "package/Shaders/Common/SurfaceMetallicRoughness.hlsli")
    for filename in ("VolumetricShadows.hlsli", "DownsampleShadowCS.hlsl"):
        compare("Shaders/VolumetricShadows/" + filename, SOURCE / "features/Volumetric Shadows/Shaders/VolumetricShadows" / filename)
    compare("Shaders/Features/VolumetricShadows.ini", SOURCE / "features/Volumetric Shadows/Shaders/Features/VolumetricShadows.ini")
    configs = SOURCE / "package/SKSE/Plugins/GPUParticles"
    for source in sorted(configs.rglob("*")):
        if source.is_file():
            compare("SKSE/Plugins/GPUParticles/" + source.relative_to(configs).as_posix(), source)
    compare("SKSE/Plugins/CommunityShaders/Translations/en.json", SOURCE / "package/SKSE/Plugins/CommunityShaders/Translations/en.json")
    current_ini = SOURCE / "features/GPUParticles/Shaders/Features/GPUParticles.ini"
    if not re.search(r"(?mi)^Version\s*=\s*1-20-0\s*$", current_ini.read_text(encoding="utf-8-sig")):
        failures.append("Current GPUParticles feature version is not 1-20-0")
    # The feature tree is a wholesale package, not a stale merge. No extra shader
    # may silently survive in the official addon after transactional publication.
    expected = {row["path"] for row in rows if row["path"].startswith("Shaders/GPUParticles/")}
    actual = {path.relative_to(addon).as_posix() for path in (addon / "Shaders/GPUParticles").rglob("*") if path.is_file()}
    for extra in sorted(actual - expected):
        failures.append(f"Unexpected stale feature file: {extra}")
    result = {
        "passed": not failures,
        "featureVersion": "1-20-0",
        "comparison": "Current actual workspace bytes, not HEAD; Release DLL vs AIO vs addon",
        "checkedFiles": len(rows),
        "failures": failures,
        "files": rows,
        "limits": "Package byte identity only. Requires matching base Community Shaders 1.9.0 data; no game, NIF Demand, VR, performance, or overall acceptance claim.",
    }
    (output / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"MESH_CANDIDATE_BYTE_CHECK={'PASS' if not failures else 'FAIL'} FILES={len(rows)}")
    for failure in failures:
        print(failure)
    print(f"EVIDENCE={output}")
    return int(bool(failures))


if __name__ == "__main__":
    raise SystemExit(main())
