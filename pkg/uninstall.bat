@echo off
setlocal enabledelayedexpansion

echo === DS-ORCA MK3 Driver Offline Uninstaller ===

net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Administrator privileges are required. Please run as Administrator. 1>&2
    exit /b 1
)

set "PKG_DIR=%~dp0"
if "%PKG_DIR:~-1%"=="\" set "PKG_DIR=%PKG_DIR:~0,-1%"

set "IS_X64=0"
if /i "%PROCESSOR_ARCHITECTURE%"=="AMD64" set "IS_X64=1"
if defined PROCESSOR_ARCHITEW6432 set "IS_X64=1"

set "SYS_NATIVE=%SystemRoot%\System32"
if "%IS_X64%"=="1" if defined PROCESSOR_ARCHITEW6432 set "SYS_NATIVE=%SystemRoot%\Sysnative"

set "REG_VIEW="
if "%IS_X64%"=="1" set "REG_VIEW=/reg:64"

set "PF_NATIVE=%ProgramFiles%"
if "%IS_X64%"=="1" if defined ProgramW6432 set "PF_NATIVE=%ProgramW6432%"

set "PANEL_SRC=%PKG_DIR%\x86\ds_orca_panel.exe"
if "%IS_X64%"=="1" set "PANEL_SRC=%PKG_DIR%\x64\ds_orca_panel.exe"

set "PNPUTIL_EXE=pnputil.exe"
if exist "%SYS_NATIVE%\pnputil.exe" set "PNPUTIL_EXE=%SYS_NATIVE%\pnputil.exe"
set "REG_EXE=reg.exe"
if exist "%SYS_NATIVE%\reg.exe" set "REG_EXE=%SYS_NATIVE%\reg.exe"

set "PANEL_DIR=%PF_NATIVE%\DS-ORCA MK3"
set "PANEL_EXE=%PANEL_DIR%\ds_orca_panel.exe"

rem 1. Stop ds_orca_panel.exe BEFORE driver removal so no \ctrl handle stays open
echo Stopping DS-ORCA MK3 Control Panel if running...
if exist "%PANEL_EXE%" (
    "%PANEL_EXE%" --exit >nul 2>&1
) else if exist "%PANEL_SRC%" (
    "%PANEL_SRC%" --exit >nul 2>&1
)
taskkill /f /im ds_orca_panel.exe >nul 2>&1
ver >nul

rem 2. Remove autostart Run entry, PanelPath registry key, and installed panel directory
"%REG_EXE%" delete "HKLM\Software\Microsoft\Windows\CurrentVersion\Run" /v "DS-ORCA MK3 Control Panel" /f %REG_VIEW% >nul 2>&1
"%REG_EXE%" delete "HKLM\Software\DS-ORCA-MK3" /f %REG_VIEW% >nul 2>&1
if exist "%PANEL_DIR%" (
    echo Removing "%PANEL_DIR%"...
    rmdir /s /q "%PANEL_DIR%"
    if exist "%PANEL_DIR%" (
        echo [WARN] Could not remove "%PANEL_DIR%" ^(file may be in use^).
    )
) else (
    echo [INFO] "%PANEL_DIR%" not present.
)

if "%IS_X64%"=="1" (
    if exist "%SYS_NATIVE%\ds_orca_asio64.dll" (
        echo Unregistering 64-bit ASIO DLL...
        "%SYS_NATIVE%\regsvr32.exe" /u /s "%SYS_NATIVE%\ds_orca_asio64.dll"
        del /f /q "%SYS_NATIVE%\ds_orca_asio64.dll"
        if exist "%SYS_NATIVE%\ds_orca_asio64.dll" (
            echo [WARN] Could not remove %SYS_NATIVE%\ds_orca_asio64.dll ^(file may be in use^).
        )
    ) else (
        echo [INFO] %SYS_NATIVE%\ds_orca_asio64.dll not present.
    )

    if exist "%SystemRoot%\SysWOW64\ds_orca_asio32.dll" (
        echo Unregistering 32-bit ASIO DLL...
        "%SystemRoot%\SysWOW64\regsvr32.exe" /u /s "%SystemRoot%\SysWOW64\ds_orca_asio32.dll"
        del /f /q "%SystemRoot%\SysWOW64\ds_orca_asio32.dll"
        if exist "%SystemRoot%\SysWOW64\ds_orca_asio32.dll" (
            echo [WARN] Could not remove %SystemRoot%\SysWOW64\ds_orca_asio32.dll ^(file may be in use^).
        )
    ) else (
        echo [INFO] %SystemRoot%\SysWOW64\ds_orca_asio32.dll not present.
    )
) else (
    if exist "%SystemRoot%\System32\ds_orca_asio32.dll" (
        echo Unregistering 32-bit ASIO DLL...
        "%SystemRoot%\System32\regsvr32.exe" /u /s "%SystemRoot%\System32\ds_orca_asio32.dll"
        del /f /q "%SystemRoot%\System32\ds_orca_asio32.dll"
        if exist "%SystemRoot%\System32\ds_orca_asio32.dll" (
            echo [WARN] Could not remove %SystemRoot%\System32\ds_orca_asio32.dll ^(file may be in use^).
        )
    ) else (
        echo [INFO] %SystemRoot%\System32\ds_orca_asio32.dll not present.
    )
)

echo Enumerating Driver Store packages via pnputil -e...
set "FOUND_INF=0"
for /f "tokens=*" %%L in ('"%PNPUTIL_EXE%" -e 2^>nul ^| findstr /i \.inf') do (
    for %%T in (%%L) do (
        if /i "%%~xT"==".inf" (
            set "OEM_INF=%%~nxT"
            if exist "%SystemRoot%\INF\!OEM_INF!" (
                findstr /i /c:"ds_orca_uac2.sys" "%SystemRoot%\INF\!OEM_INF!" >nul 2>&1
                if not errorlevel 1 (
                    set "FOUND_INF=1"
                    echo Removing driver package !OEM_INF! via pnputil -f -d...
                    "%PNPUTIL_EXE%" -f -d "!OEM_INF!"
                    set "DEL_RC=!ERRORLEVEL!"
                    if not "!DEL_RC!"=="0" (
                        echo [WARN] pnputil -f -d "!OEM_INF!" failed with exit code !DEL_RC!.
                    )
                )
            )
        )
    )
)

if "%FOUND_INF%"=="0" (
    echo [INFO] No ds_orca_uac2.inf OEM package found in Driver Store.
)

echo === DS-ORCA MK3 Driver uninstallation complete. ===
exit /b 0
