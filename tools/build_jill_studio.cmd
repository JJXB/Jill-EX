@echo off
rem Build the combined Jill asset studio (tools\jill_studio).
rem It links the engine core and the in-engine JILL MAKER editor from port/src
rem and needs SDL2 from vcpkg, like build.cmd / build_demo_studio.cmd.
rem
rem   tools\build_jill_studio.cmd           configure and build (x64)
rem   tools\build_jill_studio.cmd install   install sdl2:x64-windows first
setlocal
set ROOT=%~dp0..
set JILL_VCPKG=%VCPKG_ROOT%
if "%JILL_VCPKG%"=="" set JILL_VCPKG=C:\vcpkg

set VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" (
    echo Cannot find vcvars64.bat. Edit tools\build_jill_studio.cmd.
    exit /b 1
)
call "%VCVARS%" >nul

if /I "%~1"=="install" (
    if not exist "%JILL_VCPKG%\vcpkg.exe" (
        echo vcpkg.exe not found under %JILL_VCPKG%
        exit /b 1
    )
    "%JILL_VCPKG%\vcpkg.exe" install sdl2:x64-windows
    if errorlevel 1 exit /b 1
)

set TOOLCHAIN=
if exist "%JILL_VCPKG%\scripts\buildsystems\vcpkg.cmake" (
    set TOOLCHAIN="-DCMAKE_TOOLCHAIN_FILE=%JILL_VCPKG%/scripts/buildsystems/vcpkg.cmake"
)

cmake -S "%ROOT%\tools\jill_studio" -B "%ROOT%\tools\jill_studio\build" -A x64 %TOOLCHAIN%
if errorlevel 1 exit /b 1
cmake --build "%ROOT%\tools\jill_studio\build" --config Release
if errorlevel 1 exit /b 1

echo.
echo Built %ROOT%\tools\jill_studio\build\jill_studio.exe
echo Run it with tools\run_jill_studio.cmd (asset paths come from jill.ini).
