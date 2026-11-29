param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label=('run-'+[DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$build=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\transaction-contract01\$Label"
if(Test-Path $build){throw 'New evidence run required'}
for($cursor=$build;$cursor;$cursor=Split-Path -Parent $cursor){if((Test-Path $cursor)-and((Get-Item $cursor).Attributes-band[IO.FileAttributes]::ReparsePoint)){throw 'Reparse output ancestor'}}
New-Item -ItemType Directory $build|Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$features=Join-Path $root 'CommunityShaders\src\Features'
$protected=@("$features\GPUParticles.cpp","$features\GPUParticles.h","$root\CommunityShaders\src\Buffer.h")
$protected+=@(Get-ChildItem "$features\GPUParticlesMesh*" -File|ForEach-Object FullName)
$protected+=@(Get-ChildItem "$PSScriptRoot\mesh_transaction_contract_*" -File|ForEach-Object FullName)
$protected+=$PSCommandPath
$protected+=Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles\MeshSurfaceLighting.hlsli'
function Snapshot([string]$name){$s=($protected|Sort-Object -Unique|ForEach-Object{(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash+'  '+$_})-join "`n";[IO.File]::WriteAllText("$build\$name.sha256.txt",$s,$utf8);return $s}
function Native([string]$exe,[string[]]$arguments,[string]$stage){
 $quoted=($arguments|ForEach-Object{'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'})-join ' '
 [IO.File]::WriteAllText("$build\$stage.command.txt",$exe+"`n"+($arguments-join"`n"),$utf8)
 $options=@{FilePath=$exe;WorkingDirectory=$build;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$build\$stage.stdout.log";RedirectStandardError="$build\$stage.stderr.log"};if($quoted){$options.ArgumentList=$quoted}
 $p=Start-Process @options;$handle=$p.Handle;$p.WaitForExit();$p.Refresh();$code=$p.ExitCode
 [IO.File]::AppendAllText("$build\native-exits.log","$stage=$code`n",$utf8);Write-Host "$stage=$code";return $code
}
$before=Snapshot 'sources-before'
try{
 if((Native (Get-Command python).Source @("$PSScriptRoot\mesh_transaction_contract_extract.py",$root,$build) 'extract')-ne 0){throw 'extract failed'}
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community';Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll";Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
 $vcpkg=Join-Path $root 'CommunityShaders\build\ALL\vcpkg_installed\x64-windows-static-md-release'
 $arguments=@('/nologo','/std:c++latest','/EHsc','/MD','/O2','/Zi','/W3','/DNOMINMAX','/DGPUPARTICLES_MESH_LOADER_OFFLINE','/utf-8',"/I$build","/I$features","/I$vcpkg\include",'/external:W0',"$PSScriptRoot\mesh_transaction_contract_probe.cpp","$features\GPUParticlesMeshLoader.cpp","/Fe:$build\transaction.exe",'/link','/DEBUG','dbghelp.lib',"$vcpkg\lib\DirectXTex.lib",'d3d11.lib','d3dcompiler.lib','dxgi.lib','dxguid.lib','windowscodecs.lib','ole32.lib','uuid.lib','windowsapp.lib')
 if((Native (Get-Command cl.exe).Source $arguments 'compile')-ne 0){throw 'compile failed'}
 if((Native "$build\transaction.exe" @($build) 'behavior')-ne 0){throw 'Production transaction RED; preserve evidence'}
 Write-Host ([IO.File]::ReadAllText("$build\behavior.stdout.log"))
 $negative=@($arguments|ForEach-Object{if($_ -eq "/Fe:$build\transaction.exe"){"/Fe:$build\transaction-negative.exe"}else{$_}})
 $negative=@('/DMESH_TRANSACTION_NEGATIVE_LEDGER')+$negative
 if((Native (Get-Command cl.exe).Source $negative 'negative-compile')-ne 0){throw 'Negative must compile'}
 New-Item -ItemType Directory "$build\negative"|Out-Null
 if((Native "$build\transaction-negative.exe" @("$build\negative") 'negative-behavior')-ne 1){throw 'Negative must fail numeric ledger assertion'}
 if(!([IO.File]::ReadAllText("$build\negative-behavior.stderr.log").Contains('independent actual Create ByteWidths equal MainRuntime unified GPU ledger'))){throw 'Negative failed for wrong reason'}
}finally{$after=Snapshot 'sources-after';if($before-cne$after){throw 'Source drift invalidates evidence'}}
Write-Host "MESH_TRANSACTION_CONTRACT_EVIDENCE=$build"
# The final native negative control intentionally exits 1; do not leak that expected code to callers.
exit 0
