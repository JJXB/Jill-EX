@echo off
rem Build Jill-EX for PSP using PSPSDK inside WSL2 Ubuntu.
rem
rem   build_psp.cmd           full build + JillEX-PSP.zip + release copy
rem   build_psp.cmd clean     remove port\psp\build
rem
rem Set PSPDEV inside WSL if the SDK is not at ~/pspdev.
setlocal
set ROOT=%~dp0
wsl -d Ubuntu -- bash -c 'bash "$(wslpath "$1")" "${@:2}"' _ "%ROOT%build_psp.sh" %*
exit /b %ERRORLEVEL%
