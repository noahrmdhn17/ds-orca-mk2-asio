@echo off
setlocal enabledelayedexpansion

pushd "%~dp0.."
set "REPO_ROOT=%CD%"

call :build_arch x64 x64 ds_orca_asio64.dll asio_host_test64.exe || goto :fail
call :build_arch x86 Win32 ds_orca_asio32.dll asio_host_test32.exe || goto :fail

echo Built dual-arch ASIO DLLs and test hosts successfully.
popd
exit /b 0

:build_arch
setlocal
set "TC_ARCH=%~1"
set "VS_PLAT=%~2"
set "DLL_NAME=%~3"
set "TEST_EXE=%~4"

call "%REPO_ROOT%\scripts\toolchain_env.cmd" %TC_ARCH%
if errorlevel 1 (
    endlocal
    exit /b 1
)

set "OUT_DIR=%REPO_ROOT%\build\%VS_PLAT%\Release"
set "OBJ_DIR=%REPO_ROOT%\build\obj\%VS_PLAT%\Release\asio"
set "TEST_OBJ_DIR=%REPO_ROOT%\build\obj\%VS_PLAT%\Release\asio_test"

if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"
if not exist "%TEST_OBJ_DIR%" mkdir "%TEST_OBJ_DIR%"

if /I "%TC_ARCH%"=="x64" (
    set "LINK_MACH=/MACHINE:X64"
) else (
    set "LINK_MACH=/MACHINE:X86"
)

set "CFLAGS=/nologo /MT /O2 /W4 /WX /GS /EHsc /std:c++17 /DUNICODE /D_UNICODE /DWIN32 /DNDEBUG /D_WINDOWS /D_USRDLL /D_WIN32_WINNT=0x0600 /DNTDDI_VERSION=0x06000000 /I"%REPO_ROOT%" /I"%REPO_ROOT%\asio" /c"
set "TEST_CFLAGS=/nologo /MT /O2 /W4 /WX /GS /EHsc /std:c++17 /DUNICODE /D_UNICODE /DWIN32 /DNDEBUG /D_CONSOLE /D_WIN32_WINNT=0x0600 /DNTDDI_VERSION=0x06000000 /I"%REPO_ROOT%" /I"%REPO_ROOT%\asio" /c"
set "LIBS=ole32.lib user32.lib advapi32.lib setupapi.lib avrt.lib uuid.lib"

rc /nologo /I"%REPO_ROOT%\asio" /fo"%OBJ_DIR%\control_panel.res" "%REPO_ROOT%\asio\control_panel.rc" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\ds_orca_asio.obj" "%REPO_ROOT%\asio\ds_orca_asio.cpp" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\control_panel.obj" "%REPO_ROOT%\asio\control_panel.cpp" || goto :arch_fail

link /nologo /DLL %LINK_MACH% /SUBSYSTEM:WINDOWS,6.00 /OPT:REF /OPT:ICF ^
    /DEF:"%REPO_ROOT%\asio\ds_orca_asio.def" ^
    /OUT:"%OUT_DIR%\%DLL_NAME%" ^
    "%OBJ_DIR%\ds_orca_asio.obj" ^
    "%OBJ_DIR%\control_panel.obj" ^
    "%OBJ_DIR%\control_panel.res" ^
    %LIBS% || goto :arch_fail

cl %TEST_CFLAGS% /Fo"%TEST_OBJ_DIR%\asio_host_test.obj" "%REPO_ROOT%\tests\asio_host_test.cpp" || goto :arch_fail
link /nologo %LINK_MACH% /SUBSYSTEM:CONSOLE,6.00 /OPT:REF /OPT:ICF ^
    /OUT:"%REPO_ROOT%\build\%TEST_EXE%" ^
    "%TEST_OBJ_DIR%\asio_host_test.obj" ^
    ole32.lib advapi32.lib setupapi.lib user32.lib || goto :arch_fail

endlocal
exit /b 0

:arch_fail
endlocal
exit /b 1

:fail
echo ASIO build FAILED. 1>&2
popd
exit /b 1
