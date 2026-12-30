@echo off
setlocal
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS echo Visual Studio with C++ was not found. & exit /b 1
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build mkdir build
if not exist dist mkdir dist
set FLAGS=/nologo /std:c++17 /EHsc /O2 /MT /W4 /utf-8 /DUNICODE /I third_party\openxr /Fobuild\
cl %FLAGS% /LD layer\gazeradio.cpp /Fe:dist\gazeradio.dll /link /IMPLIB:build\gazeradio.lib d2d1.lib dwrite.lib windowscodecs.lib ole32.lib ws2_32.lib d3d11.lib d3dcompiler.lib user32.lib winmm.lib || exit /b 1
cl %FLAGS% tests\layer_test.cpp /Fe:build\layer_test.exe /link d3d11.lib dxgi.lib user32.lib d3dcompiler.lib ole32.lib windowscodecs.lib ws2_32.lib || exit /b 1
if not exist dist\flat mkdir dist\flat
cl %FLAGS% /LD layer\flat.cpp /Fe:dist\flat\dxgi.dll /link /IMPLIB:build\flat.lib /DELAYLOAD:d3d11.dll /DELAYLOAD:d3dcompiler_47.dll d3d11.lib d3dcompiler.lib delayimp.lib ole32.lib shell32.lib user32.lib advapi32.lib || exit /b 1
