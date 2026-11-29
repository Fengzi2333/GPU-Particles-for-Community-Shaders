@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++latest /EHsc /W4 /WX /I CommunityShaders\build\ALL\cross-billboard-20261111\worker\fix1 tools\gpuparticles-regression\cross_fix1_fixture.cpp /Fe:CommunityShaders\build\ALL\cross-billboard-20261111\worker\fix1\cross_fix1.exe /Fo:CommunityShaders\build\ALL\cross-billboard-20261111\worker\fix1\cross_fix1.obj
exit /b %errorlevel%
