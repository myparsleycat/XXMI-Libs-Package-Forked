@echo off
setlocal
call "%~dp0..\common\msvc.bat" || exit /b 1
set "root=%~dp0..\..\.."
set "reshade=%root%\ThirdPartyLibs\ReShade\source"
set "minhook=%root%\ThirdPartyLibs\MinHook-lib\x64-windows-static"
if not exist "%~dp0bin" mkdir "%~dp0bin"
pushd "%~dp0bin" || exit /b 1
copy /y "%root%\x64\Release\d3d11.dll" wrapper.dll >nul || exit /b 1
cl /nologo /LD /O2 /MT "%~dp0..\dx12\fake_nvapi.cpp" /link /noentry /out:hook_owner.dll /implib:hook_owner.lib || exit /b 1
cl /nologo /LD /O2 /MT "%~dp0foreign_hook.cpp" /link /out:foreign_hook.dll || exit /b 1
link /nologo /dll /noentry /machine:x64 /out:hook_forwarder.dll /export:ByName=hook_owner.nvapi_QueryInterface /export:WithSuffix=hook_owner.dll.nvapi_QueryInterface hook_owner.lib || exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /Gy /MT /FIWindows.h /I"%root%" /I"%root%\DirectX11" /I"%reshade%" /I"%minhook%\include" ^
  "%~dp0hook_lifetime.cpp" "%root%\DirectX11\HookSupport.cpp" "%reshade%\hook.cpp" ^
  "%reshade%\hook_manager.cpp" "%reshade%\dll_log.cpp" "%reshade%\dll_main.cpp" ^
  /link /opt:ref /out:hook_lifetime.exe "%minhook%\lib\minhook.x64.lib" || exit /b 1
hook_lifetime.exe
exit /b %errorlevel%
