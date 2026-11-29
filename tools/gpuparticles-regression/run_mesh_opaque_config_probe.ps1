param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Run=([DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-opaque-fix\config-$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing existing config run'}
New-Item -ItemType Directory -Path "$out\sources" | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
function Text([string]$Path,[string]$Value){[IO.File]::WriteAllText($Path,$Value,$utf8)}
$manifest=New-Object System.Collections.Generic.List[object]
function Freeze([string]$Path,[string]$Dest){
 $hash=(Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash
 [IO.File]::WriteAllBytes($Dest,[IO.File]::ReadAllBytes($Path))
 if((Get-FileHash -Algorithm SHA256 -LiteralPath $Dest).Hash -ne $hash){throw 'Frozen copy mismatch'}
 $manifest.Add([pscustomobject]@{Source=$Path;Frozen=$Dest;SHA256=$hash})
}
$visited=@{}
function Header([string]$Path){
 $name=Split-Path $Path -Leaf
 if($visited.ContainsKey($name)){return}
 $visited[$name]=$true;Freeze $Path "$out\sources\$name"
 $text=[IO.File]::ReadAllText("$out\sources\$name")
 foreach($m in [regex]::Matches($text,'(?m)^\s*#\s*include\s*"([^"\r\n]+)"')){
  if($m.Groups[1].Value.Contains('/') -or $m.Groups[1].Value.Contains('\')){throw 'Unexpected nonlocal quoted header'}
  Header (Join-Path (Split-Path $Path) $m.Groups[1].Value)
 }
}
Header "$root\CommunityShaders\src\Features\GPUParticlesMeshOpaqueFog.h"
Freeze "$root\CommunityShaders\src\Features\GPUParticles.cpp" "$out\sources\GPUParticles.cpp"
Freeze "$root\CommunityShaders\src\Features\GPUParticles.h" "$out\sources\GPUParticles.h"
Freeze "$PSScriptRoot\mesh_opaque_config_probe.cpp" "$out\sources\mesh_opaque_config_probe.cpp"
Freeze $PSCommandPath "$out\sources\run_mesh_opaque_config_probe.ps1"
$cpp=[IO.File]::ReadAllText("$out\sources\GPUParticles.cpp")
$begin=$cpp.IndexOf('const std::string blendMode = GetIniString(ini, "Emitter", "BlendMode", "Additive");')
$end=$cpp.IndexOf('if (parsed.renderMode == RenderMode::Mesh) {',$begin)
if($begin -lt 0 -or $end -le $begin){throw 'Production mode extraction boundary changed'}
$body=$cpp.Substring($begin,$end-$begin)
$guard='if (parsed.blendMode == BlendMode::Opaque && parsed.renderMode != RenderMode::Mesh)'
if(([regex]::Matches($body,[regex]::Escape($guard))).Count -ne 1){throw 'Missing single non-Mesh Opaque guard'}
Text "$out\sources\opaque-modes.generated.inl" $body
Text "$out\sources\opaque-modes-negative.generated.inl" ($body.Replace($guard,'if (false)'))
$header=[IO.File]::ReadAllText("$out\sources\GPUParticles.h")
$enums=foreach($name in @('BlendMode','RenderMode')){
 $start=$header.IndexOf("enum class $name");if($start -lt 0){throw 'Enum extraction boundary changed'}
 $open=$header.IndexOf('{',$start);$close=$header.IndexOf('};',$open);if($close -lt 0){throw 'Enum closure missing'}
 $header.Substring($start,$close+2-$start)
}
Text "$out\sources\opaque-modes.generated.h" (($enums -join "`n")+"`n")
function Native([string]$Program,[string[]]$Arguments,[string]$Stage,[int]$Expected=0){
 $quoted=($Arguments|ForEach-Object{'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'}) -join ' '
 Text "$out\$Stage.command.txt" ($Program+"`n"+($Arguments -join "`n"))
 $p=Start-Process -FilePath $Program -ArgumentList $quoted -WorkingDirectory $out -NoNewWindow -PassThru -RedirectStandardOutput "$out\$Stage.stdout.log" -RedirectStandardError "$out\$Stage.stderr.log"
 $handle=$p.Handle;$p.WaitForExit();$p.Refresh();$code=$p.ExitCode
 [IO.File]::AppendAllText("$out\native-exits.log","$Stage=$code expected=$Expected`n",$utf8)
 Write-Output "$Stage=$code expected=$Expected"
 if($null -eq $code -or $code -ne $Expected){throw "Unexpected native exit $Stage=$code"}
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$cl=(Get-Command cl.exe).Source
foreach($variant in @('production','negative')){
 New-Item -ItemType Directory -Path "$out\$variant" | Out-Null
 $arguments=@('/nologo','/Bv','/std:c++latest','/EHsc','/O2','/W4','/WX','/utf-8',"/I$out\sources","/Fo$out\$variant.obj","/Fe$out\$variant.exe","$out\sources\mesh_opaque_config_probe.cpp")
 if($variant -eq 'negative'){$arguments+=@('/D','OPAQUE_CONFIG_NEGATIVE=1')}
 Native $cl $arguments "$variant-compile"
 $expected=if($variant -eq 'production'){0}else{2}
 Native "$out\$variant.exe" @("$out\$variant") "$variant-run" $expected
}
$bad=@(Import-Csv -LiteralPath "$out\negative\assertions.csv"|Where-Object {$_.case -like 'opaque_nonmesh_rejected_*' -and $_.pass -eq '0'})
if($bad.Count -ne 5){throw 'Non-Mesh mutant failed for the wrong reason'}
foreach($item in $manifest){if((Get-FileHash -Algorithm SHA256 -LiteralPath $item.Source).Hash -ne $item.SHA256){throw "Source drift: $($item.Source)"}}
$manifest | Export-Csv -NoTypeInformation -Encoding UTF8 -LiteralPath "$out\source-sha256.csv"
Text "$out\result.txt" "MESH_OPAQUE_CONFIG_SUITE=PASS`nproduction=0`ncompiled_nonmesh_guard_mutant=2 failed_original_mode_assertions=5`nScope=verbatim production enum and mode-selection prefix; INI retrieval/diagnostics named fixtures; actual production FogData mapping/layout/uint validation; not full LoadEmitterIni/engine execution`n"
Write-Output "MESH_OPAQUE_CONFIG_SUITE=PASS evidence=$out"
exit 0
