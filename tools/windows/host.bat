@echo off
rem host.bat [port] [name]   hosts a BLACK TDM match (UDP 1508 by default, same as LAN discovery -
rem see host_port/discovery_port in black.toml if you want both at once)
setlocal
call "%~dp0find_black.bat" || exit /b 1
set "PORT=%~1"
if "%PORT%"=="" set "PORT=1508"
set "NAME=%~2"
if "%NAME%"=="" set "NAME=%USERNAME%"
pushd "%BLACK_DIR%" || exit /b 1
"%BLACK_EXE%" --tdm --host %PORT% --name "%NAME%"
