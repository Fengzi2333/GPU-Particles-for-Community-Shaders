@echo off
setlocal enabledelayedexpansion
cd /d "d:\Documents\SSEMod\extern\CommunityShaders"
set LOG=d:\Documents\SSEMod\NewMod\_fetch2.log
set GOPT=-c http.lowSpeedLimit=1000 -c http.lowSpeedTime=600

echo === START === > "%LOG%"

echo === [1] STREAMLINE CHECKOUT RETRY === >> "%LOG%"
for /l %%i in (1,1,3) do (
  echo -- attempt %%i -- >> "%LOG%"
  git %GOPT% -C "extern/Streamline-DX12" fetch --depth 1 origin a9ed1f58436864891f68b0458300464dc53d9a69 >> "%LOG%" 2>&1
  echo SL_FETCH_EXIT=!ERRORLEVEL! >> "%LOG%"
  git %GOPT% -C "extern/Streamline-DX12" checkout -f FETCH_HEAD >> "%LOG%" 2>&1
  echo SL_CO_EXIT=!ERRORLEVEL! >> "%LOG%"
  if !ERRORLEVEL! EQU 0 (echo SL_OK >> "%LOG%" & goto :ffx)
)

:ffx
echo === [2] FIDELITYFX === >> "%LOG%"
rmdir /s /q ".git\modules\extern\FidelityFX-SDK" 2>nul
rmdir /s /q "extern\FidelityFX-SDK" 2>nul
mkdir "extern\FidelityFX-SDK" 2>nul
git init --separate-git-dir="d:/Documents/SSEMod/extern/CommunityShaders/.git/modules/extern/FidelityFX-SDK" "extern/FidelityFX-SDK" >> "%LOG%" 2>&1
git -C "extern/FidelityFX-SDK" remote add origin "https://github.com/alandtse/FidelityFX-SDK-DX11" >> "%LOG%" 2>&1
for /l %%i in (1,1,3) do (
  echo -- attempt %%i -- >> "%LOG%"
  git %GOPT% -C "extern/FidelityFX-SDK" fetch --depth 1 origin d3fc8bcd27050a4a77a664b6e40d4ac3538b032f >> "%LOG%" 2>&1
  echo FFX_FETCH_EXIT=!ERRORLEVEL! >> "%LOG%"
  git %GOPT% -C "extern/FidelityFX-SDK" checkout -f FETCH_HEAD >> "%LOG%" 2>&1
  echo FFX_CO_EXIT=!ERRORLEVEL! >> "%LOG%"
  if !ERRORLEVEL! EQU 0 (echo FFX_OK >> "%LOG%" & goto :done)
)

:done
echo === ALL DONE === >> "%LOG%"
