@echo off
call "%~dp0..\common\msvc.bat" || exit /b 1
cd /d "%~dp0"
if not exist bin mkdir bin
cl /nologo /std:c++23 /EHsc /W4 /Fe:bin\discovery.exe /Fo:bin\ discovery.cpp || exit /b 1
bin\discovery.exe
