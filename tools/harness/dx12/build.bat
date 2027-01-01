@echo off
call "%~dp0..\common\msvc.bat" || exit /b 1
cd /d "%~dp0"
if not exist bin mkdir bin
cl /nologo /std:c++23 /Zc:__cplusplus /O2 /EHsc /W3 /Zi /D_CRT_SECURE_NO_WARNINGS /Fe:bin\harness.exe /Fo:bin\ /Fd:bin\harness.pdb harness.cpp ..\..\..\DirectX11\desktop\Protocol.cpp || exit /b 1
if not exist bin\fake_nvapi mkdir bin\fake_nvapi
cl /nologo /O2 /LD /W3 /Fe:bin\fake_nvapi\nvapi64.dll /Fo:bin\fake_nvapi\ fake_nvapi.cpp
