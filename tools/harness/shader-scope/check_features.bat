@echo off
setlocal
if "%~1"=="" exit /b 2
call "%~dp0..\common\msvc.bat" || exit /b 1
set "root=%~dp0..\..\.."
set "output=%~2"
if not defined output set "output=%~dp0bin"
if not exist "%output%" mkdir "%output%"
cl /nologo /std:c++23 /Zc:__cplusplus /O2 /EHsc /W4 /MT /DNOMINMAX /I"%root%" /Fe:"%output%\features.exe" /Fo:"%output%\\" "%~dp0check_features.cpp" "%root%\DirectX11\ShaderRecords.cpp" "%root%\x64\Release\ShaderFingerprint.lib" || exit /b 1
"%output%\features.exe" "%~1"
exit /b %errorlevel%
