"""Builds the deployable GPUParticles addon zip out of the AIO tree.

The addon is a CS incremental package: the DLL, the feature's shader folder, the
feature ini, the emitter configuration and the translations. The layout inside the
zip is the game's own Data layout, so it can be dropped over an existing install.

    python tools/gpuparticles-regression/package_addon.py <version>

prints the archive path, the file count, the size and the SHA256.
"""

import hashlib
import pathlib
import sys
import zipfile

ROOT = pathlib.Path(r"D:\Documents\SSEMod\NewMod\CommunityShaders")
AIO = ROOT / "build" / "ALL" / "aio"


def collect() -> list[tuple[pathlib.Path, str]]:
    files: list[tuple[pathlib.Path, str]] = [
        (AIO / "SKSE/Plugins/CommunityShaders.dll", "SKSE/Plugins/CommunityShaders.dll"),
        (AIO / "Shaders/Features/GPUParticles.ini", "Shaders/Features/GPUParticles.ini"),
        # PointLighting.hlsli and native LLF share indexing math in these headers.
        (AIO / "Shaders/LightLimitFix/Common.hlsli", "Shaders/LightLimitFix/Common.hlsli"),
        (AIO / "Shaders/LightLimitFix/LightLimitFix.hlsli", "Shaders/LightLimitFix/LightLimitFix.hlsli"),
        (
            AIO / "SKSE/Plugins/GPUParticles/Emitters/default.ini",
            "SKSE/Plugins/GPUParticles/Emitters/default.ini",
        ),
        (
            AIO / "SKSE/Plugins/CommunityShaders/Translations/en.json",
            "SKSE/Plugins/CommunityShaders/Translations/en.json",
        ),
        # The volumetric shadow helper and the downsample shader that reads the
        # OPTIONAL ESRAM shadow map. Both are part of the GPUParticles shadow
        # path: the GPUParticles shadow diagnostic reads the PRODUCTION's own
        # decomposition out of the helper (the helper was split in 1-13-0), and
        # the production's sampler only reaches the map's second mip with the
        # fixed LOD range (1-13-4). The downsample shader degrades to the main
        # shadow map when the ESRAM map is not there (1-13-4). Without these
        # files the install keeps the base Community Shaders' versions, and the
        # shadow the particles are lit by is not the one this package measures.
        (
            AIO / "Shaders/VolumetricShadows/VolumetricShadows.hlsli",
            "Shaders/VolumetricShadows/VolumetricShadows.hlsli",
        ),
        (
            AIO / "Shaders/VolumetricShadows/DownsampleShadowCS.hlsl",
            "Shaders/VolumetricShadows/DownsampleShadowCS.hlsl",
        ),
        # The feature ini of the volumetric shadows, so that the install
        # visibly carries the version of the shaders above.
        (
            AIO / "Shaders/Features/VolumetricShadows.ini",
            "Shaders/Features/VolumetricShadows.ini",
        ),
    ]
    for shader in sorted((AIO / "Shaders/GPUParticles").glob("*")):
        if shader.is_file():
            files.append((shader, f"Shaders/GPUParticles/{shader.name}"))
    return files


def main() -> int:
    version = sys.argv[1] if len(sys.argv) > 1 else "1-9-0"
    out = ROOT / "build" / "ALL" / f"GPUParticles-Addon-{version}.zip"

    files = collect()
    missing = [str(path) for path, _ in files if not path.is_file()]
    if missing:
        print("MISSING:", *missing, sep="\n  ")
        return 1

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as archive:
        for path, name in files:
            archive.write(path, name)

    data = out.read_bytes()
    print(f"archive : {out}")
    print(f"files   : {len(files)}")
    print(f"bytes   : {len(data)}")
    print(f"sha256  : {hashlib.sha256(data).hexdigest().upper()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
