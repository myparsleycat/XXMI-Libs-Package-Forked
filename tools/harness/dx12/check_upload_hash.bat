@echo off
setlocal
call "%~dp0..\common\msvc.bat" || exit /b 1
if not exist "%~dp0bin\upload-hash" mkdir "%~dp0bin\upload-hash"
pushd "%~dp0bin\upload-hash" || exit /b 1
set "repo=..\..\..\..\.."
set "dx12=%repo%\DirectX11\dx12"
set "crc=%repo%\ThirdPartyLibs\CRC32C"
fxc /nologo /T cs_5_0 /E main /Fh UploadHashShader.h /Vn upload_hash_shader "%dx12%\UploadHash.hlsl" || exit /b 1
cl /nologo /O2 /EHsc /std:c++23 /Zc:__cplusplus /W3 /DCRC32C_STATIC=1 /I. /I"%repo%" /I"%crc%" /Fe:upload_hash.exe ..\..\upload_hash.cpp "%dx12%\UploadHashGpu.cpp" "%crc%\crc32c.cpp" d3d12.lib dxgi.lib || exit /b 1
upload_hash.exe
exit /b %errorlevel%
