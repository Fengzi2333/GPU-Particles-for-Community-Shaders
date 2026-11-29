import argparse
import hashlib
import locale
import os
from datetime import datetime, timezone
from pathlib import Path
import re
import shutil
import subprocess


HERE = Path(__file__).resolve().parent
REPO = HERE.parent
DIAGNOSTIC = REPO / "CommunityShaders/build/ALL/particle-collision-g0/diagnostic01"
FIXTURES = DIAGNOSTIC / "shader-proof-test"
BASELINE = HERE / "CollisionShaderProof.baseline.h"
CANDIDATE = DIAGNOSTIC / "CollisionShaderProof.h"
EXPECTED_BASELINE = "22c1412e5bbf8002c9e903681f293455460ef8b377fe69175d86b6a6f7454f2b"
VS18 = Path(r"C:\Program Files\Microsoft Visual Studio\18\Community")
SDK = "10.0.26100.0"


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_logged(command, log, env, prefix=()):
    result = subprocess.run(command, cwd=log.parent, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding=locale.getpreferredencoding(False), errors="replace", check=False)
    lines = [*prefix, f"COMMAND={subprocess.list2cmdline(command)}", result.stdout.rstrip("\n"), f"EXIT={result.returncode}"]
    report = "\n".join(lines) + "\n"
    log.write_text(report, encoding="utf-8")
    print(report, end="", flush=True)
    if result.returncode != 0:
        raise SystemExit(result.returncode)


def main():
    parser = argparse.ArgumentParser(description="Offline ShaderProof regression (run from the VS18 x64 developer shell).")
    parser.add_argument("--run-name", default=datetime.now(timezone.utc).strftime("run-%Y%m%d-%H%M%S-%f"))
    args = parser.parse_args()
    if not re.fullmatch(r"run-[a-zA-Z0-9-]+", args.run_name):
        parser.error("--run-name must be a new run-* directory name")
    cl = shutil.which("cl.exe")
    if not cl or not Path(cl).is_relative_to(VS18) or os.environ.get("VSCMD_ARG_TGT_ARCH") != "x64" or \
            os.environ.get("WindowsSDKVersion", "").rstrip("\\") != SDK:
        parser.error(f"activate the local VS18 x64 developer shell with SDK {SDK}")
    if sha256(BASELINE) != EXPECTED_BASELINE:
        parser.error("frozen ShaderProof baseline hash mismatch")

    out = HERE / args.run_name
    out.mkdir(exist_ok=False)
    env = os.environ.copy()
    for key in ("CL", "_CL_", "LINK", "_LINK_"):
        env.pop(key, None)
    env.update(TEMP=str(out), TMP=str(out), VSCMD_SKIP_SENDTELEMETRY="1")
    test = HERE / "ShaderProofTests.cpp"
    inputs = (BASELINE, CANDIDATE, test, Path(__file__).resolve(), *sorted(FIXTURES.glob("*.cso")))
    manifest = [f"SDK={SDK}", *(f"SHA256={sha256(path)} PATH={path.relative_to(REPO)}" for path in inputs)]
    run_logged([cl, "/nologo", "/Bv", "/std:c++latest", "/EHsc", "/permissive-", "/W4", "/WX", "/O2", "/MT", "/utf-8",
                f"/I{REPO / 'CommunityShaders/src'}", "/FoShaderProofTests.obj", "/FeShaderProofTests.exe", str(test),
                "/link", "d3d11.lib", "d3dcompiler.lib"], out / "build.log", env, manifest)
    run_logged([str(out / "ShaderProofTests.exe"), str(FIXTURES)], out / "result.log", env)


if __name__ == "__main__":
    main()
