@echo off
setlocal
call "%~dp0..\common\msvc.bat" || exit /b 1
set "root=%~dp0..\..\.."
call "%root%\tools\msbuild\build-safetyhook.bat" Release || exit /b 1
set "safetyhook=%root%\build\safetyhook\Release"
if not exist "%~dp0bin" mkdir "%~dp0bin"
pushd "%~dp0bin" || exit /b 1
copy /y "%root%\x64\Release\d3d11.dll" wrapper.dll >nul || exit /b 1
cl /nologo /LD /O2 /MT "%~dp0..\dx12\fake_nvapi.cpp" /link /noentry /out:hook_owner.dll /implib:hook_owner.lib || exit /b 1
cl /nologo /LD /O2 /MT "%~dp0foreign_hook.cpp" /link /out:foreign_hook.dll || exit /b 1
link /nologo /dll /noentry /machine:x64 /out:hook_forwarder.dll /export:ByName=hook_owner.nvapi_QueryInterface /export:WithSuffix=hook_owner.dll.nvapi_QueryInterface hook_owner.lib || exit /b 1
cl /nologo /std:c++23 /EHsc /O2 /Gy /MT /I"%root%" /I"%root%\DirectX11" /I"%safetyhook%\_deps\safetyhook-src\include" ^
  "%~dp0hook_lifetime.cpp" "%root%\DirectX11\HookSupport.cpp" ^
  /link /opt:ref /out:hook_lifetime.exe /libpath:"%safetyhook%\lib" safetyhook.lib Zydis.lib Zycore.lib || exit /b 1
hook_lifetime.exe || exit /b 1
rem A fresh process excludes traps left by earlier tests at reused addresses.
hook_lifetime.exe trampoline-fault
exit /b %errorlevel%
