@echo off
rem Run the Jill asset studio from the repository root so relative paths and
rem jill.ini [paths] behave like the game.
setlocal
set ROOT=%~dp0..
cd /d "%ROOT%"
if not exist "%ROOT%\tools\jill_studio\build\jill_studio.exe" (
    echo Not built yet: run tools\build_jill_studio.cmd first.
    exit /b 1
)
"%ROOT%\tools\jill_studio\build\jill_studio.exe" %*
