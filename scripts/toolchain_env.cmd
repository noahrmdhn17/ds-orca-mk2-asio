@echo off
rem Configure PATH, INCLUDE, LIB, and WDK variables from local .tools\toolchain.
rem Usage:
rem   call scripts\toolchain_env.cmd [x64|x86|km|km_x64|km_x86]
rem   scripts\toolchain_env.cmd [x64|x86|km|km_x64|km_x86] <command> [args...]

set "DSORCA_ARCH=x64"
set "DSORCA_KM=0"
set "DSORCA_SHIFT=0"
if /I "%~1"=="x64" (
    set "DSORCA_ARCH=x64"
    set "DSORCA_SHIFT=1"
) else if /I "%~1"=="x86" (
    set "DSORCA_ARCH=x86"
    set "DSORCA_SHIFT=1"
) else if /I "%~1"=="km" (
    set "DSORCA_ARCH=x64"
    set "DSORCA_KM=1"
    set "DSORCA_SHIFT=1"
) else if /I "%~1"=="km_x64" (
    set "DSORCA_ARCH=x64"
    set "DSORCA_KM=1"
    set "DSORCA_SHIFT=1"
) else if /I "%~1"=="km_x86" (
    set "DSORCA_ARCH=x86"
    set "DSORCA_KM=1"
    set "DSORCA_SHIFT=1"
)

set "TOOLCHAIN_ROOT="
if defined DSORCA_TOOLCHAIN if exist "%DSORCA_TOOLCHAIN%\kits\Include" set "TOOLCHAIN_ROOT=%DSORCA_TOOLCHAIN%"
if not defined TOOLCHAIN_ROOT if exist "%~dp0..\.tools\toolchain\kits\Include" (
    for %%I in ("%~dp0..\.tools\toolchain") do set "TOOLCHAIN_ROOT=%%~fI"
)
if not defined TOOLCHAIN_ROOT if exist "%~dp0..\..\..\.tools\toolchain\kits\Include" (
    for %%I in ("%~dp0..\..\..\.tools\toolchain") do set "TOOLCHAIN_ROOT=%%~fI"
)
if not defined TOOLCHAIN_ROOT (
    echo ERROR: Could not locate .tools\toolchain directory. 1>&2
    exit /b 1
)

set "SDK_VER=10.0.26100.0"
set "KITS_ROOT=%TOOLCHAIN_ROOT%\kits"
if defined DSORCA_VS_ROOT (
    set "VS_ROOT=%DSORCA_VS_ROOT%"
) else (
    set "VS_ROOT=%TOOLCHAIN_ROOT%\vs"
)
set "VC_VER=14.44.35207"
if not exist "%VS_ROOT%\VC\Tools\MSVC\%VC_VER%\bin\Hostx64" (
    set "VC_VER="
    for /f "delims=" %%V in ('dir /b /ad /o-n "%VS_ROOT%\VC\Tools\MSVC" 2^>nul') do (
        if not defined VC_VER set "VC_VER=%%V"
    )
)
if not defined VC_VER (
    echo ERROR: Could not locate MSVC toolset under "%VS_ROOT%\VC\Tools\MSVC". 1>&2
    exit /b 1
)
set "VC_ROOT=%VS_ROOT%\VC\Tools\MSVC\%VC_VER%"

if "%DSORCA_KM%"=="1" (
    if /I "%DSORCA_ARCH%"=="x86" (
        set "WDK_VER=10.0.22621.0"
    ) else (
        set "WDK_VER=10.0.26100.0"
    )
) else (
    set "WDK_VER=%SDK_VER%"
)

set "WDK_KM_INC=%KITS_ROOT%\Include\%WDK_VER%\km"
set "WDK_SHARED_INC=%KITS_ROOT%\Include\%WDK_VER%\shared"
set "WDK_KM_LIB=%KITS_ROOT%\Lib\%WDK_VER%\km\%DSORCA_ARCH%"

set "PATH=%VC_ROOT%\bin\Hostx64\%DSORCA_ARCH%;%VS_ROOT%\MSBuild\Current\Bin\amd64;%KITS_ROOT%\bin\%SDK_VER%\x64;%KITS_ROOT%\bin\%SDK_VER%\x86;%PATH%"
if "%DSORCA_KM%"=="1" (
    set "INCLUDE=%WDK_KM_INC%;%WDK_KM_INC%\crt;%WDK_SHARED_INC%;%VC_ROOT%\include"
    set "LIB=%WDK_KM_LIB%;%VC_ROOT%\lib\%DSORCA_ARCH%"
) else (
    set "INCLUDE=%VC_ROOT%\include;%KITS_ROOT%\Include\%SDK_VER%\um;%KITS_ROOT%\Include\%SDK_VER%\shared;%KITS_ROOT%\Include\%SDK_VER%\ucrt;%KITS_ROOT%\Include\%SDK_VER%\winrt"
    set "LIB=%VC_ROOT%\lib\%DSORCA_ARCH%;%KITS_ROOT%\ucrt\%DSORCA_ARCH%;%KITS_ROOT%\um\%DSORCA_ARCH%;%KITS_ROOT%\Lib\%SDK_VER%\um\%DSORCA_ARCH%"
)

if "%DSORCA_SHIFT%"=="1" shift
if "%~1"=="" exit /b 0

set "DSORCA_CMD="
:collect_args
if "%~1"=="" goto run_cmd
if defined DSORCA_CMD (
    set "DSORCA_CMD=%DSORCA_CMD% %1"
) else (
    set "DSORCA_CMD=%1"
)
shift
goto collect_args

:run_cmd
%DSORCA_CMD%
exit /b %ERRORLEVEL%
