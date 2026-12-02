@echo off
setlocal
pushd "%~dp0" || exit /b 1
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%V in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsroot=%%V"
if not defined vsroot (
    echo Install Visual Studio with Desktop development with C++ and Windows SDK.
    exit /b 1
)
call "%vsroot%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build\app mkdir build\app || exit /b 1
set "bridgeTarget=build\app\RezoBridge.exe"
if not "%~1"=="" set "bridgeTarget=%~1"
call :build
set "buildResult=%errorlevel%"
for %%F in (main bridge usbip config stick_pad install port_name ui_theme makcu_settings input_bindings binding_diagram legacy_makcu legacy_settings) do (
    if exist "build\app\%%F.obj" del /q "build\app\%%F.obj"
    if exist "build\app\%%F.obj" if "%buildResult%"=="0" set "buildResult=1"
)
popd
exit /b %buildResult%

:build
rc /nologo /fo build\app\app.res src\app.rc || exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /W4 /utf-8 /MT /DUNICODE /D_UNICODE /DNOMINMAX /Fo"build\app\\" src\main.cpp src\bridge.cpp src\usbip.cpp src\config.cpp src\stick_pad.cpp src\install.cpp src\port_name.cpp src\ui_theme.cpp src\makcu_settings.cpp src\input_bindings.cpp src\binding_diagram.cpp src\legacy_makcu.cpp src\legacy_settings.cpp /Fe:"%bridgeTarget%" /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED build\app\app.res ws2_32.lib user32.lib gdi32.lib comctl32.lib advapi32.lib setupapi.lib newdev.lib cfgmgr32.lib msports.lib uuid.lib shell32.lib ole32.lib gdiplus.lib dwmapi.lib uxtheme.lib /MANIFESTDEPENDENCY:"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'"
exit /b %errorlevel%
