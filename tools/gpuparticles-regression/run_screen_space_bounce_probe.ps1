param([ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Label = 'regression')
$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path "$PSScriptRoot\..\..\CommunityShaders").Path
$out = Join-Path $cs "build\ALL\gp-reuse-t5\$Label"
$particles = Join-Path $cs 'features\GPUParticles\Shaders'
$ssgi = Join-Path $cs 'features\Screen Space GI\Shaders'
$source = Join-Path $particles 'GPUParticles\ParticleScreenSpaceBounceCS.hlsl'
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
New-Item -ItemType Directory -Path $out -Force | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /O2 "$PSScriptRoot\screen_space_bounce_probe.cpp" /Fe:screen_space_bounce_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "T5 fixture compilation failed ($LASTEXITCODE)" }
    foreach ($ribbon in 0,1) {
        foreach ($mode in 0,1,2) {
            $defines = @('/D','COMPUTESHADER=1','/D','WINPC=1','/D','DX11=1','/D','GI=1')
            if ($mode -eq 1) { $defines += @('/D','HALF_RES=1') }
            if ($mode -eq 2) { $defines += @('/D','QUARTER_RES=1') }
            if ($ribbon -eq 1) { $defines += @('/D','GPUPARTICLES_BOUNCE_RIBBON=1') }
            $bin = "bounce-$ribbon-$mode.bin"
            & $fxc /nologo /T cs_5_0 /E GatherParticleScreenSpaceBounce /Ges /O3 /WX @defines /I $particles /I $ssgi /I "$cs\package\Shaders" /Fo $bin $source
            if ($LASTEXITCODE -ne 0) { throw "T5 shader compilation failed: $bin ($LASTEXITCODE)" }
            & '.\screen_space_bounce_probe.exe' $bin $mode $ribbon
            if ($LASTEXITCODE -ne 0) { throw "T5 WARP regression failed: $bin ($LASTEXITCODE)" }
        }
    }
} finally {
    Pop-Location
}
Write-Output 'GPUPARTICLES_SCREEN_SPACE_BOUNCE_EXIT=0'
