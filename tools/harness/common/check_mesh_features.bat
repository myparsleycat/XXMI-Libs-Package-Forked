@echo off
setlocal
call "%~dp0msvc.bat" || exit /b 1
if "%~1"=="" exit /b 1
if not exist "%~1" mkdir "%~1" || exit /b 1
pushd "%~1" || exit /b 1
cl /nologo /std:c++23 /O2 /EHsc /W4 /Fe:mesh_features.exe "%~dp0mesh_features.cpp" "%~dp0..\..\..\DirectX11\mesh\Features.cpp" "%~dp0..\..\..\DirectX11\mesh\Analysis.cpp" "%~dp0..\..\..\DirectX11\mesh\Resources.cpp" || exit /b 1
python "%~dp0make_lod.py" . dx11 mesh original || exit /b 1
mesh_features.exe
set "result=%errorlevel%"
popd
exit /b %result%
