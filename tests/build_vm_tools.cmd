@echo off
setlocal enabledelayedexpansion

pushd "%~dp0.."
set "REPO_ROOT=%CD%"

call :build_arch x64 x64 wasapi_player64.exe || goto :fail
call :build_arch x86 Win32 wasapi_player32.exe || goto :fail

echo Built dual-arch VM verification tools successfully.
popd
exit /b 0

:build_arch
setlocal
set "TC_ARCH=%~1"
set "VS_PLAT=%~2"
set "EXE_NAME=%~3"

call "%REPO_ROOT%\scripts\toolchain_env.cmd" %TC_ARCH%
if errorlevel 1 (
    endlocal
    exit /b 1
)

set "OBJ_DIR=%REPO_ROOT%\build\obj\%VS_PLAT%\Release\vm_tools"
if not exist "%REPO_ROOT%\build" mkdir "%REPO_ROOT%\build"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"

if /I "%TC_ARCH%"=="x64" (
    set "LINK_MACH=/MACHINE:X64"
) else (
    set "LINK_MACH=/MACHINE:X86"
)

cl /nologo /MT /O2 /W4 /WX /GS /EHsc /std:c++17 ^
    /DUNICODE /D_UNICODE /DWIN32 /DNDEBUG /D_CONSOLE ^
    /D_WIN32_WINNT=0x0600 /DNTDDI_VERSION=0x06000000 ^
    /I"%REPO_ROOT%" ^
    /Fo"%OBJ_DIR%\wasapi_player.obj" ^
    /Fe:"%REPO_ROOT%\build\%EXE_NAME%" ^
    "%REPO_ROOT%\tests\wasapi_player.cpp" ^
    /link %LINK_MACH% /SUBSYSTEM:CONSOLE,6.00 /OPT:REF /OPT:ICF ole32.lib advapi32.lib user32.lib || goto :arch_fail

echo Built %REPO_ROOT%\build\%EXE_NAME%
endlocal
exit /b 0

:arch_fail
endlocal
exit /b 1

:fail
echo VM tools build FAILED. 1>&2
popd
exit /b 1
