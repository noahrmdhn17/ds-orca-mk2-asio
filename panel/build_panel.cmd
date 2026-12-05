@echo off
setlocal enabledelayedexpansion

pushd "%~dp0.."
set "REPO_ROOT=%CD%"

call :build_arch x64 x64 || goto :fail
call :build_arch x86 Win32 || goto :fail

echo Built dual-arch control panel EXEs successfully.
popd
exit /b 0

:build_arch
setlocal
set "TC_ARCH=%~1"
set "VS_PLAT=%~2"

call "%REPO_ROOT%\scripts\toolchain_env.cmd" %TC_ARCH%
if errorlevel 1 (
    endlocal
    exit /b 1
)

set "OUT_DIR=%REPO_ROOT%\build\%VS_PLAT%\Release"
set "OBJ_DIR=%REPO_ROOT%\build\obj\%VS_PLAT%\Release\panel"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"

if /I "%TC_ARCH%"=="x64" (
    set "LINK_MACH=/MACHINE:X64"
) else (
    set "LINK_MACH=/MACHINE:X86"
)

set "CFLAGS=/nologo /W4 /WX /O2 /MT /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0600 /DNTDDI_VERSION=0x06000000 /I"%REPO_ROOT%\shared" /I"%REPO_ROOT%\panel""

rc.exe /nologo /fo "%OBJ_DIR%\panel_ui.res" "%REPO_ROOT%\panel\panel_ui.rc" || goto :arch_fail
cl.exe %CFLAGS% /c "%REPO_ROOT%\panel\panel_backend.cpp" /Fo"%OBJ_DIR%\panel_backend.obj" || goto :arch_fail
cl.exe %CFLAGS% /c "%REPO_ROOT%\panel\volume_endpoint.cpp" /Fo"%OBJ_DIR%\volume_endpoint.obj" || goto :arch_fail
cl.exe %CFLAGS% /c "%REPO_ROOT%\panel\panel_ui.cpp" /Fo"%OBJ_DIR%\panel_ui.obj" || goto :arch_fail
cl.exe %CFLAGS% /c "%REPO_ROOT%\panel\ds_orca_panel.cpp" /Fo"%OBJ_DIR%\ds_orca_panel.obj" || goto :arch_fail

link.exe /nologo %LINK_MACH% /SUBSYSTEM:WINDOWS,6.00 /OPT:REF /OPT:ICF /OUT:"%OUT_DIR%\ds_orca_panel.exe" ^
    "%OBJ_DIR%\panel_backend.obj" "%OBJ_DIR%\volume_endpoint.obj" "%OBJ_DIR%\panel_ui.obj" "%OBJ_DIR%\ds_orca_panel.obj" "%OBJ_DIR%\panel_ui.res" ^
    kernel32.lib user32.lib gdi32.lib comctl32.lib shell32.lib advapi32.lib ole32.lib setupapi.lib || goto :arch_fail

echo Built %OUT_DIR%\ds_orca_panel.exe
endlocal
exit /b 0

:arch_fail
endlocal
exit /b 1

:fail
echo Panel build FAILED. 1>&2
popd
exit /b 1
