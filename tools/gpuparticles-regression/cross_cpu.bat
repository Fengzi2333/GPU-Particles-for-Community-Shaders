@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist CommunityShaders\build\ALL\cross-billboard-20261111\worker mkdir CommunityShaders\build\ALL\cross-billboard-20261111\worker
cl /nologo /std:c++latest /EHsc /W4 /WX tools\gpuparticles-regression\cross_cpu.cpp /Fe:CommunityShaders\build\ALL\cross-billboard-20261111\worker\cross_cpu.exe /Fo:CommunityShaders\build\ALL\cross-billboard-20261111\worker\cross_cpu.obj
if errorlevel 1 exit /b %errorlevel%
CommunityShaders\build\ALL\cross-billboard-20261111\worker\cross_cpu.exe
exit /b %errorlevel%
