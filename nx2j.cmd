@echo off
rem NX2Jaguar from Windows: runs nx2j in WSL. NX2J_DISTRO picks another distribution than Ubuntu. --exec, because a shell
rem in between would eat the backslashes of Windows paths.
setlocal
if "%NX2J_DISTRO%"=="" set NX2J_DISTRO=Ubuntu
for /f "delims=" %%i in ('wsl -d %NX2J_DISTRO% wslpath -a "%~dp0."') do set NX2J_HOME=%%i
wsl -d %NX2J_DISTRO% --cd "%CD%" --exec bash "%NX2J_HOME%/nx2j" %*
