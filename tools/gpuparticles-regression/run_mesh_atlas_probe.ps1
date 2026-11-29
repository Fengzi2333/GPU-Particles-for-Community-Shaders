param(
    [Alias('Evidence')][ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = 'atlas-run01'
)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
$build = Join-Path $cs "build\ALL\mesh-20261114\atlas01\$Label"
if (Test-Path -LiteralPath $build) { throw "Evidence run already exists; choose a new -Label: $build" }
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
Write-Host "EVIDENCE=$build"
$utf8 = New-Object Text.UTF8Encoding($false)
$project = Join-Path $cs 'build\ALL\CommunityShaders.vcxproj'
$sources = @((Join-Path $dir 'mesh_atlas_probe.cpp'), (Join-Path $dir 'mesh_atlas_probe.hlsl'), $MyInvocation.MyCommand.Path, $project)
foreach ($header in @('GPUParticlesMeshAtlas.h','GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesMeshAsset.h','GPUParticlesMeshPaths.h','GPUParticlesSpritePrep.h','GPUParticlesCross.h','GPUParticlesMaterial.h')) { $sources += Join-Path $cs "src\Features\$header" }
$sources += Join-Path $cs 'src\Utils\D3D.h'
$library = Join-Path $cs 'build\ALL\vcpkg_installed\x64-windows-static-md-release\lib\DirectXTex.lib'
$sources += $library
function Snapshot([string]$Name) {
    $text = (($sources | ForEach-Object { $hash = Get-FileHash -Algorithm SHA256 -LiteralPath $_; "$($hash.Hash)  $($hash.Path)" }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $build "$Name.sha256.txt"), $text, $utf8)
    return $text
}
$script:captured = @{}
function Native([string]$Program, [string[]]$Arguments, [string]$Prefix) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Program
    $info.Arguments = (($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' ')
    $info.WorkingDirectory = $build
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $p = New-Object Diagnostics.Process
    $p.StartInfo = $info
    [void]$p.Start()
    $out = $p.StandardOutput.ReadToEndAsync()
    $err = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    $script:captured[$Prefix] = $out.Result
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stdout.txt"), $out.Result, $utf8)
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.stderr.txt"), $err.Result, $utf8)
    $meta = [ordered]@{ program=$Program; arguments=$Arguments; cwd=$build; processId=$p.Id; exitCode=$p.ExitCode }
    [IO.File]::WriteAllText((Join-Path $build "$Prefix.process.json"), ($meta | ConvertTo-Json -Depth 5), $utf8)
    return $p.ExitCode
}
$runExit=2; $before=$null; $compile=$null; $positive=$null; $negative=$null; $negativeDetected=$false; $stable=$false
try {
    $before = Snapshot 'sources-before'
    # Read the actual generated project; giant include-list lines are truncated by
    # text inspection tools, so XML extraction is used for the build configuration.
    [xml]$xml = [IO.File]::ReadAllText($project)
    $ns = New-Object Xml.XmlNamespaceManager($xml.NameTable)
    $ns.AddNamespace('m','http://schemas.microsoft.com/developer/msbuild/2003')
    $release = $xml.SelectNodes('//m:ItemDefinitionGroup', $ns) | Where-Object { $_.Condition -like '*Release*' -and $null -ne $_.ClCompile } | Select-Object -First 1
    if ($null -eq $release) { throw 'Cannot locate actual Release ClCompile settings' }
    $includes = @(([string]$release.ClCompile.AdditionalIncludeDirectories -split ';') | Where-Object { $_ -and $_ -notlike '%*' })
    $defs = @(([string]$release.ClCompile.PreprocessorDefinitions -split ';') | Where-Object { $_ -and $_ -notlike '%*' })
    $external = @([regex]::Matches([string]$release.ClCompile.AdditionalOptions, '/external:I\s+"([^"]+)"') | ForEach-Object { $_.Groups[1].Value })
    $vcpkgInclude = Join-Path $cs 'build\ALL\vcpkg_installed\x64-windows-static-md-release\include'
    if (-not ($external | Where-Object { ($_ -replace '\\','/') -eq ($vcpkgInclude -replace '\\','/') })) { throw 'Actual Release project does not list expected workspace vcpkg include' }
    $settings = [ordered]@{ includes=$includes; externalIncludes=$external; definitions=$defs; directXTex=$library; note='Only probe TU is compiled; Utils/D3D.h actual declaration, naming observation shim, no external sources compiled.' }
    [IO.File]::WriteAllText((Join-Path $build 'actual-project-settings.json'), ($settings | ConvertTo-Json -Depth 5), $utf8)
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $env:VSLANG='1033'
    $fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
    $shader = Join-Path $dir 'mesh_atlas_probe.hlsl'
    $goodBin = Join-Path $build 'positive.bin'; $badBin=Join-Path $build 'negative-slice-zero.bin'
    $goodCompile=Native $fxc @('/nologo','/WX','/T','cs_5_0','/E','main','/Fo',$goodBin,$shader) 'fxc-positive'
    $badCompile=Native $fxc @('/nologo','/WX','/T','cs_5_0','/E','main','/D','NEGATIVE_SLICE_ZERO=1','/Fo',$badBin,$shader) 'fxc-negative'
    if ($goodCompile -ne 0 -or $badCompile -ne 0) { throw 'Probe HLSL compilation failed; raw compiler evidence retained' }
    $exe = Join-Path $build 'mesh_atlas_probe.exe'
    $args = @('/nologo','/EHsc','/std:c++latest','/permissive-','/W4','/WX','/DNOMINMAX','/DNDEBUG','/DUNICODE','/D_UNICODE','/MD','/O2','/utf-8','/external:W0')
    foreach ($include in $includes) { if ($include -like '*\extern\*') { $args += "/external:I$include" } else { $args += "/I$include" } }
    foreach ($include in $external) { $args += "/external:I$include" }
    $args += @((Join-Path $dir 'mesh_atlas_probe.cpp'), "/Fe:$exe", "/Fo:$build\mesh_atlas_probe.obj", "/Fd:$build\mesh_atlas_probe.pdb", '/link', $library, 'd3d11.lib', 'dxgi.lib', 'dxguid.lib', 'windowscodecs.lib', 'ole32.lib', 'uuid.lib')
    $compile=Native (Get-Command cl.exe).Source $args 'compile'
    if ($compile -ne 0) { $runExit=$compile }
    else {
        $positive=Native $exe @($goodBin,'positive') 'positive'
        $negative=Native $exe @($badBin,'negative') 'negative-slice-zero'
        $negativeDetected=$negative -eq 1 -and $script:captured['negative-slice-zero'].Contains('NEGATIVE_TARGET_REJECTED=1')
        if ($positive -ne 0) { $runExit=$positive } elseif (-not $negativeDetected) { $runExit=4 } else { $runExit=0 }
    }
} catch {
    [IO.File]::WriteAllText((Join-Path $build 'runner.stderr.txt'), ($_ | Out-String), $utf8)
    Write-Host "RUNNER_FAILURE=$($_.Exception.Message)"
    $runExit=2
} finally {
    try { $after=Snapshot 'sources-after'; $stable=$null -ne $before -and $before -ceq $after; if (-not $stable) { $runExit=3 } }
    catch { [IO.File]::WriteAllText((Join-Path $build 'snapshot.stderr.txt'), ($_ | Out-String), $utf8);$runExit=3 }
    $text="COMPILE_EXIT=$compile`nPOSITIVE_EXIT=$positive`nNEGATIVE_EXIT=$negative`nNEGATIVE_DETECTED=$negativeDetected`nSOURCE_UNCHANGED=$stable`nRUN_EXIT=$runExit`n"
    [IO.File]::WriteAllText((Join-Path $build 'run-exit.txt'), $text, $utf8)
    Write-Host $text
}
exit $runExit
