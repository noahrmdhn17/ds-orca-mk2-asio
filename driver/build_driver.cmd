@echo off
setlocal enabledelayedexpansion

pushd "%~dp0.."
set "REPO_ROOT=%CD%"

call :build_arch km_x64 x64 || goto :fail
call :build_arch km_x86 Win32 || goto :fail

echo Built dual-arch kernel drivers successfully.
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
if /I not "%WDK_VER%"=="%SDK_VER%" (
    set "INCLUDE=%INCLUDE%;%KITS_ROOT%\Include\%SDK_VER%\shared"
)

set "OUT_DIR=%REPO_ROOT%\build\%VS_PLAT%\Release"
set "OBJ_DIR=%REPO_ROOT%\build\obj\%VS_PLAT%\Release\driver"

if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"

if /I "%TC_ARCH%"=="km_x64" (
    set "ARCH_DEF=/D_AMD64_"
    set "LFLAGS=/nologo /MACHINE:X64 /DRIVER /SUBSYSTEM:NATIVE,6.00 /INTEGRITYCHECK /ENTRY:GsDriverEntry /OPT:REF /OPT:ICF /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /NODEFAULTLIB"
    set "KLIBS=ntoskrnl.lib hal.lib portcls.lib usbd.lib BufferOverflowK.lib"
) else (
    set "ARCH_DEF=/D_X86_ /Gz"
    set "LFLAGS=/nologo /MACHINE:X86 /DRIVER /SUBSYSTEM:NATIVE,6.00 /INTEGRITYCHECK /ENTRY:GsDriverEntry@8 /SAFESEH /OPT:REF /OPT:ICF /MERGE:_TEXT=.text /MERGE:_PAGE=PAGE /NODEFAULTLIB"
    set "KLIBS=ntoskrnl.lib hal.lib portcls.lib usbd.lib BufferOverflowK.lib"
)

set "CFLAGS=/nologo /kernel /W4 /WX /GS %ARCH_DEF% /DNTDDI_VERSION=0x06000000 /D_WIN32_WINNT=0x0600 /DPOOL_NX_OPTIN=1 /Oi /O2 /I"%REPO_ROOT%" /c"
set "CPPFLAGS=/nologo /kernel /Zc:wchar_t /std:c++17 /GR- /EHs-c- /W4 /WX /GS %ARCH_DEF% /DNTDDI_VERSION=0x06000000 /D_WIN32_WINNT=0x0600 /DPOOL_NX_OPTIN=1 /Oi /O2 /I"%REPO_ROOT%" /c"

cl %CFLAGS% /Fo"%OBJ_DIR%\uac2_desc.obj" "%REPO_ROOT%\core\uac2_desc.c" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\cadence.obj" "%REPO_ROOT%\core\cadence.c" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\pcm24.obj" "%REPO_ROOT%\core\pcm24.c" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\mixer_src.obj" "%REPO_ROOT%\core\mixer_src.c" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\usb_uac2.obj" "%REPO_ROOT%\driver\usb_uac2.c" || goto :arch_fail
cl %CFLAGS% /Fo"%OBJ_DIR%\usb_isoch.obj" "%REPO_ROOT%\driver\usb_isoch.c" || goto :arch_fail
cl %CPPFLAGS% /Fo"%OBJ_DIR%\adapter.obj" "%REPO_ROOT%\driver\adapter.cpp" || goto :arch_fail
cl %CPPFLAGS% /Fo"%OBJ_DIR%\asio_iface.obj" "%REPO_ROOT%\driver\asio_iface.cpp" || goto :arch_fail
cl %CPPFLAGS% /Fo"%OBJ_DIR%\wavert.obj" "%REPO_ROOT%\driver\wavert.cpp" || goto :arch_fail
cl %CPPFLAGS% /Fo"%OBJ_DIR%\topology.obj" "%REPO_ROOT%\driver\topology.cpp" || goto :arch_fail

link %LFLAGS% /OUT:"%OUT_DIR%\ds_orca_uac2.sys" ^
    "%OBJ_DIR%\uac2_desc.obj" ^
    "%OBJ_DIR%\cadence.obj" ^
    "%OBJ_DIR%\pcm24.obj" ^
    "%OBJ_DIR%\mixer_src.obj" ^
    "%OBJ_DIR%\usb_uac2.obj" ^
    "%OBJ_DIR%\usb_isoch.obj" ^
    "%OBJ_DIR%\adapter.obj" ^
    "%OBJ_DIR%\asio_iface.obj" ^
    "%OBJ_DIR%\wavert.obj" ^
    "%OBJ_DIR%\topology.obj" ^
    %KLIBS% || goto :arch_fail

echo Built %OUT_DIR%\ds_orca_uac2.sys successfully.
endlocal
exit /b 0

:arch_fail
endlocal
exit /b 1

:fail
echo Build FAILED. 1>&2
popd
exit /b 1
