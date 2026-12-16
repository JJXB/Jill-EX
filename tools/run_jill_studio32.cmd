@echo off
setlocal
set ROOT=%~dp0..
cd /d "%ROOT%"
if not exist "%ROOT%\tools\jill_studio\build32\jill_studio.exe" (
    echo Not built yet: run tools\build_jill_studio32.cmd first.
    exit /b 1
)
"%ROOT%\tools\jill_studio\build32\jill_studio.exe" %*
