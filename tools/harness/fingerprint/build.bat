@echo off
call "%~dp0..\common\msvc.bat" || exit /b 1
cd /d "%~dp0"
if not exist bin mkdir bin
cl /nologo /std:c++23 /O2 /EHsc /W3 /Fe:bin\sample.exe /Fo:bin\ sample.cpp d3d11.lib d3dcompiler.lib
