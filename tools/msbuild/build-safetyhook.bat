@echo off
setlocal
call "%~dp0..\harness\common\msvc.bat" || exit /b 1
set "root=%~dp0..\.."
set "configuration=%~1"
set "output=%root%\build\safetyhook\%configuration%"
cmake -S "%root%\ThirdPartyLibs\SafetyHook" -B "%output%" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=%configuration% || exit /b 1
cmake --build "%output%" --target safetyhook
exit /b %errorlevel%
