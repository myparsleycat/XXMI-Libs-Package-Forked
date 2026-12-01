@echo off
call "%~dp0..\common\msvc.bat" || exit /b 1
cd /d "%~dp0"
if not exist bin mkdir bin
set "source=../../../DirectX11/VideoTexture.cpp"
if not "%~1"=="" set "source=%~f1"
python extract_state.py "%source%" bin\state.inc || exit /b 1
cl /nologo /std:c++23 /O2 /EHsc /W4 /Fe:bin\state.exe /Fo:bin\ state.cpp
