param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy_regression_paths.ps1"
$workspaceRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$allowed=Join-Path $workspaceRoot 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
$evidence=Assert-LegacyRegressionDirectory $OutputDirectory $allowed
if(Test-Path -LiteralPath $evidence){throw 'Model evidence already exists'}
New-Item -ItemType Directory -Path $evidence | Out-Null
$encoding=New-Object Text.UTF8Encoding($false)
$original=[IO.File]::ReadAllText("$PSScriptRoot\transmittance_scattering_probe.cpp")
$a=$original.IndexOf(' if(spatialApply){');$b=$original.IndexOf(' if(mode=="math"){',$a)
if($a -lt 0 -or $b -le $a){throw 'Original spatial case anchors missing'}
$body=[IO.File]::ReadAllText("$PSScriptRoot\legacy_regression_scattering_case.inc")
$fixture=$original.Substring(0,$a)+" if(spatialApply){`n"+$body+"`n }`n"+$original.Substring($b)
$fixture=$fixture.Replace('int main(int argc,char** argv)',"#include `"legacy_regression_scattering_oracle.h`"`nint main(int argc,char** argv)")
[IO.File]::WriteAllText("$evidence\legacy_regression_scattering_model.cpp",$fixture,$encoding)
Copy-Item -LiteralPath "$PSScriptRoot\legacy_regression_scattering_oracle.h","$PSScriptRoot\legacy_regression_scattering_case.inc" -Destination $evidence
$shaderRoot=Join-Path $workspaceRoot 'CommunityShaders'
$manifest=ConvertFrom-Json ([IO.File]::ReadAllText("$shaderRoot\build\ALL\l4-consumption\baseline-task2a-manifest.json"))
$features=@($manifest.PSObject.Properties.Name | Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'} | ForEach-Object {($_ -split '/Shaders/')[0]+'/Shaders'} | Sort-Object -Unique)
$inputs=@("$PSScriptRoot\transmittance_scattering_probe.cpp","$PSScriptRoot\transmittance_scattering_probe.hlsl","$PSScriptRoot\legacy_regression_scattering_oracle.h","$PSScriptRoot\legacy_regression_scattering_case.inc",$PSCommandPath,"$shaderRoot\features\Effects11\Shaders\Effects11\ApplyVolumetricRaysPS.hlsl","$shaderRoot\package\Shaders\Common\GPUParticlesTransmittance.hlsli","$shaderRoot\package\Shaders\Common\GPUParticlesTransmittanceQuery.hlsli","$shaderRoot\package\Shaders\Common\Random.hlsli")
$before=@($inputs | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath $_ | Select-Object Path,Hash})
$before | ConvertTo-Json -Depth 4 | Out-File "$evidence\source-before.json" -Encoding utf8
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$records=@();$failed=0
try {
    Invoke-LegacyRegressionEnvironment $evidence {
        Push-Location $evidence
        try {
            $messages=@(& cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 legacy_regression_scattering_model.cpp /Fe:model.exe /link d3d11.lib d3dcompiler.lib dxguid.lib 2>&1)
            $code=$LASTEXITCODE;$messages | Out-File "$evidence\host-compile.log" -Encoding utf8
            $code | Out-File "$evidence\host-compile.exit.txt" -Encoding utf8
            if($code -ne 0){throw 'New model host failed compilation'}
            foreach($case in @('apply-positive','xy-positive','square-T-negative','fade-bypass-negative','nearest-tau-negative')) {
                $directory=Join-Path $evidence $case;New-Item -ItemType Directory -Path $directory | Out-Null
                $xy=$case -in @('xy-positive','nearest-tau-negative')
                $negative=$case.EndsWith('-negative')
                $overlay=Join-Path $directory 'overlay';New-Item -ItemType Directory -Path $overlay | Out-Null
                if($case -eq 'square-T-negative') {
                    $relative='Effects11/ApplyVolumetricRaysPS.hlsl'
                    $text=[IO.File]::ReadAllText("$shaderRoot\features\Effects11\Shaders\$relative")
                    $old='1.0 - GPUParticlesTransmittanceAtWorldPosition(samplePosition + FrameBuffer::CameraPosAdjust.xyz)'
                    if(!$text.Contains($old)){throw 'Square-T mutation anchor missing'}
                    $text=$text.Replace($old,'1.0 - pow(GPUParticlesTransmittanceAtWorldPosition(samplePosition + FrameBuffer::CameraPosAdjust.xyz), 2)')
                } elseif($case -eq 'fade-bypass-negative') {
                    $relative='Common/GPUParticlesTransmittance.hlsli';$text=[IO.File]::ReadAllText("$shaderRoot\package\Shaders\$relative")
                    $old='return smoothstep(0, 1, min(edge.x, min(edge.y, edge.z)));'
                    if(!$text.Contains($old)){throw 'Fade mutation anchor missing'}
                    $text=$text.Replace($old,'return 1.0;')
                } elseif($case -eq 'nearest-tau-negative') {
                    $relative='Common/GPUParticlesTransmittanceQuery.hlsli';$text=[IO.File]::ReadAllText("$shaderRoot\package\Shaders\$relative")
                    $a=$text.IndexOf('float4 weights =');$b=$text.IndexOf(';',$a)
                    if($a -lt 0 -or $b -le $a){throw 'XY mutation anchor missing'}
                    $text=$text.Remove($a,$b+1-$a).Insert($a,'float4 weights = float4(1, 0, 0, 0);')
                }
                if($negative){$destination=Join-Path $overlay $relative;New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null;[IO.File]::WriteAllText($destination,$text,$encoding)}
                $entry=if($xy){"$directory\query-probe.hlsl"}else{"$PSScriptRoot\transmittance_scattering_probe.hlsl"}
                if($xy){[IO.File]::WriteAllText($entry,'#include "Common/GPUParticlesTransmittance.hlsli"'+"`n"+'float4 probeMain(float4 pixel : SV_Position) : SV_Target0 { return GPUParticlesTransmittanceAtWorldPosition(float3(10000,20000,30050)).xxxx; }',$encoding)}
                $arguments=@('/nologo','/Ges','/O3','/Gis','/Vi','/T','ps_5_0','/E','probeMain','/I',$overlay,'/I',"$shaderRoot\package\Shaders")
                foreach($feature in $features){$arguments+=@('/I',(Join-Path $workspaceRoot $feature))}
                $arguments+=@('/D','PROBE_APPLY','/D','CLOUD_SHADOWS','/D','PSHADER','/Fo',"$directory\shader.bin",$entry)
                $arguments | ConvertTo-Json | Out-File "$directory\fxc-arguments.json" -Encoding utf8
                $ErrorActionPreference='Continue'
                $messages=@(& 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe' @arguments 2>&1);$compileExit=$LASTEXITCODE
                $ErrorActionPreference='Stop'
                $messages | ForEach-Object {$_.ToString()} | Out-File "$directory\compile.log" -Encoding utf8
                $compileExit | Out-File "$directory\compile.exit.txt" -Encoding utf8
                if($compileExit -ne 0){throw "Model shader did not compile: $case (not behavior RED)"}
                $nativeArguments=@("$directory\shader.bin",'apply-spatial');if($xy){$nativeArguments+='xy'}
                $ErrorActionPreference='Continue'
                $messages=@(& "$evidence\model.exe" @nativeArguments 2>&1);$runtimeExit=$LASTEXITCODE
                $ErrorActionPreference='Stop'
                $messages | ForEach-Object {$_.ToString()} | Out-File "$directory\runtime.log" -Encoding utf8
                $runtimeExit | Out-File "$directory\runtime.exit.txt" -Encoding utf8
                $assertion=if($xy){'Apply public XY bilinear matches independent double oracle'}else{'Apply 16 native-weighted samples match independent public-query double oracle'}
                $accepted=if($negative){$runtimeExit -eq 1 -and ($messages -join "`n").Contains("FAIL: $assertion")}else{$runtimeExit -eq 0}
                if(!$accepted){$script:failed++}
                $script:records+=[PSCustomObject]@{Case=$case;CompileExit=$compileExit;RuntimeExit=$runtimeExit;ExpectedBehaviorObserved=$accepted;Assertion=$assertion;BytecodeSHA256=(Get-FileHash "$directory\shader.bin" -Algorithm SHA256).Hash}
                Write-Host "$case COMPILE=$compileExit RUNTIME=$runtimeExit EXPECTED=$accepted"
                $messages | ForEach-Object {Write-Host $_.ToString()}
            }
        } finally {Pop-Location}
    }
} finally {
    $after=@($inputs | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath $_ | Select-Object Path,Hash})
    $changed=($before.Hash -join ',') -ne ($after.Hash -join ',')
    $after | ConvertTo-Json -Depth 4 | Out-File "$evidence\source-after.json" -Encoding utf8
    [PSCustomObject]@{Cases=$records;SourceChanged=$changed;OriginalAssertionFilesModified=$false;Tolerance=0.00003;HistoricalHardOracleRetained=$true} | ConvertTo-Json -Depth 5 | Out-File "$evidence\execution.json" -Encoding utf8
    Get-ChildItem -LiteralPath $evidence -Recurse -File | Where-Object {$_.Extension -in @('.cpp','.h','.inc','.hlsl','.hlsli')} | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName | Select-Object Path,Hash} | ConvertTo-Json -Depth 4 | Out-File "$evidence\artifact-sha256.json" -Encoding utf8
}
if($changed){$failed++}
Write-Output "SCATTERING_MODEL_FAILED=$failed"
exit $failed
