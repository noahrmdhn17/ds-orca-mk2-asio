@echo off
setlocal enabledelayedexpansion

echo === DS-ORCA MK3 Driver Offline Installer ===

rem 1. Verify administrator privileges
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
set "BCDEDIT_EXE=bcdedit.exe"
if exist "%SYS_NATIVE%\bcdedit.exe" set "BCDEDIT_EXE=%SYS_NATIVE%\bcdedit.exe"
set "REG_EXE=reg.exe"
if exist "%SYS_NATIVE%\reg.exe" set "REG_EXE=%SYS_NATIVE%\reg.exe"

set "PANEL_DIR=%PF_NATIVE%\DS-ORCA MK3"
set "PANEL_EXE=%PANEL_DIR%\ds_orca_panel.exe"

set "NO_LAUNCH=0"
:parse_args
if "%~1"=="" goto :args_done
if /i "%~1"=="--no-launch" set "NO_LAUNCH=1"
if /i "%~1"=="/no-launch" set "NO_LAUNCH=1"
if /i "%~1"=="/silent" set "NO_LAUNCH=1"
shift
goto :parse_args
:args_done

rem Verify required package files exist
for %%F in (
    "ds_orca_uac2.inf"
    "ds_orca_uac2.cat"
    "ds_orca_test_root.cer"
    "ds_orca_test_root_sha1.cer"
    "ds_orca_asio64.dll"
    "ds_orca_asio32.dll"
    "x64\ds_orca_uac2.sys"
    "x86\ds_orca_uac2.sys"
    "x64\ds_orca_panel.exe"
    "x86\ds_orca_panel.exe"
) do (
    if not exist "%PKG_DIR%\%%~F" (
        echo [ERROR] Missing required package file: %PKG_DIR%\%%~F 1>&2
        exit /b 1
    )
)

rem Stop any running ds_orca_panel.exe before updating driver or files
echo Stopping any running DS-ORCA MK3 Control Panel instance...
if exist "%PANEL_EXE%" (
    "%PANEL_EXE%" --exit >nul 2>&1
) else (
    "%PANEL_SRC%" --exit >nul 2>&1
)
taskkill /f /im ds_orca_panel.exe >nul 2>&1
ver >nul

rem 2. Query bcdedit for testsigning status (warn clearly on x64 if not Yes)
set "TS_ENABLED=0"
for /f "tokens=1,2*" %%A in ('"%BCDEDIT_EXE%" /enum {current} 2^>nul ^| findstr /i testsigning') do (
    if /i "%%B"=="Yes" set "TS_ENABLED=1"
)
if "%TS_ENABLED%"=="0" (
    if "%IS_X64%"=="1" (
        echo [WARN] Test Signing mode is NOT enabled ^(bcdedit testsigning != Yes^).
        echo [WARN] 64-bit Windows Vista/7/8.1/10/11 will not load test-signed ds_orca_uac2.sys until enabled:
        echo [WARN]   bcdedit /set testsigning on
        echo [WARN]   shutdown /r /t 0
    ) else (
        echo [INFO] Test Signing mode is not enabled ^(not required on 32-bit x86 once root cert is trusted^).
    )
) else (
    echo [OK] Test Signing mode is enabled.
)

rem 3. Import test root certificates offline into LocalMachine\Root and TrustedPublisher
for %%C in ("ds_orca_test_root_sha1.cer" "ds_orca_test_root.cer") do (
    echo Importing %%~C into LocalMachine\Root...
    certutil -addstore -f Root "%PKG_DIR%\%%~C"
    if errorlevel 1 (
        echo [ERROR] Failed to import %%~C into Root store. 1>&2
        exit /b 1
    )

    echo Importing %%~C into LocalMachine\TrustedPublisher...
    certutil -addstore -f TrustedPublisher "%PKG_DIR%\%%~C"
    if errorlevel 1 (
        echo [ERROR] Failed to import %%~C into TrustedPublisher store. 1>&2
        exit /b 1
    )
)

rem 4. Install PnP driver package using Windows Vista+ compatible pnputil flags
echo Installing WDM UAC2 driver package via pnputil -i -a...
"%PNPUTIL_EXE%" -i -a "%PKG_DIR%\ds_orca_uac2.inf"
set "PNP_RC=%ERRORLEVEL%"
if "%PNP_RC%"=="0" goto :pnp_ok
if "%PNP_RC%"=="3010" (
    echo [WARN] pnputil reported reboot required ^(exit code 3010^).
    goto :pnp_ok
)
if "%PNP_RC%"=="259" (
    echo [INFO] pnputil -i -a returned 259; ensuring package is staged via pnputil -a...
    "%PNPUTIL_EXE%" -a "%PKG_DIR%\ds_orca_uac2.inf"
    set "PNP_STAGE_RC=!ERRORLEVEL!"
    if "!PNP_STAGE_RC!"=="0" (
        echo [OK] Driver package staged or already up to date ^(re-plug device if not yet attached^).
        goto :pnp_ok
    )
    if "!PNP_STAGE_RC!"=="3010" (
        echo [WARN] pnputil -a reported reboot required ^(exit code 3010^).
        echo [OK] Driver package staged or already up to date ^(re-plug device if not yet attached^).
        goto :pnp_ok
    )
    if "!PNP_STAGE_RC!"=="259" (
        set "EXISTING_OEM_INF="
        for %%I in ("%SystemRoot%\INF\oem*.inf") do (
            if not defined EXISTING_OEM_INF (
                findstr /i /c:"ds_orca_uac2.sys" "%%~I" >nul 2>&1
                if not errorlevel 1 set "EXISTING_OEM_INF=%%~nxI"
            )
        )
        if defined EXISTING_OEM_INF (
            echo [OK] Driver package staged or already up to date as !EXISTING_OEM_INF! ^(re-plug device if not yet attached^).
            goto :pnp_ok
        )
    )
    echo [ERROR] pnputil -i -a returned 259 and pnputil -a failed with exit code !PNP_STAGE_RC!. 1>&2
    exit /b !PNP_STAGE_RC!
)
echo [ERROR] pnputil -i -a failed with exit code %PNP_RC%. 1>&2
exit /b %PNP_RC%

:pnp_ok

rem 5. Copy and register architecture-appropriate ASIO COM DLLs
if "%IS_X64%"=="1" (
    echo Installing 64-bit ASIO DLL to %SYS_NATIVE%\ds_orca_asio64.dll...
    copy /y "%PKG_DIR%\ds_orca_asio64.dll" "%SYS_NATIVE%\ds_orca_asio64.dll" >nul
    if errorlevel 1 (
        echo [ERROR] Failed to copy ds_orca_asio64.dll to %SYS_NATIVE%. 1>&2
        exit /b 1
    )
    "%SYS_NATIVE%\regsvr32.exe" /s "%SYS_NATIVE%\ds_orca_asio64.dll"
    if errorlevel 1 (
        echo [ERROR] Failed to register %SYS_NATIVE%\ds_orca_asio64.dll. 1>&2
        exit /b 1
    )

    if exist "%SystemRoot%\SysWOW64" (
        echo Installing 32-bit ASIO DLL to %SystemRoot%\SysWOW64\ds_orca_asio32.dll...
        copy /y "%PKG_DIR%\ds_orca_asio32.dll" "%SystemRoot%\SysWOW64\ds_orca_asio32.dll" >nul
        if errorlevel 1 (
            echo [ERROR] Failed to copy ds_orca_asio32.dll to %SystemRoot%\SysWOW64. 1>&2
            exit /b 1
        )
        "%SystemRoot%\SysWOW64\regsvr32.exe" /s "%SystemRoot%\SysWOW64\ds_orca_asio32.dll"
        if errorlevel 1 (
            echo [ERROR] Failed to register %SystemRoot%\SysWOW64\ds_orca_asio32.dll. 1>&2
            exit /b 1
        )
    ) else (
        echo [WARN] %SystemRoot%\SysWOW64 does not exist; skipping 32-bit ASIO DLL installation.
    )
) else (
    echo Installing 32-bit ASIO DLL to %SystemRoot%\System32\ds_orca_asio32.dll...
    copy /y "%PKG_DIR%\ds_orca_asio32.dll" "%SystemRoot%\System32\ds_orca_asio32.dll" >nul
    if errorlevel 1 (
        echo [ERROR] Failed to copy ds_orca_asio32.dll to %SystemRoot%\System32. 1>&2
        exit /b 1
    )
    "%SystemRoot%\System32\regsvr32.exe" /s "%SystemRoot%\System32\ds_orca_asio32.dll"
    if errorlevel 1 (
        echo [ERROR] Failed to register %SystemRoot%\System32\ds_orca_asio32.dll. 1>&2
        exit /b 1
    )
)

rem 6. Install DS-ORCA MK3 System-Tray Control Panel and register autostart
echo Installing DS-ORCA MK3 Control Panel to "%PANEL_EXE%"...
if not exist "%PANEL_DIR%" (
    mkdir "%PANEL_DIR%"
    if errorlevel 1 (
        echo [ERROR] Failed to create directory "%PANEL_DIR%". 1>&2
        exit /b 1
    )
)
copy /y "%PANEL_SRC%" "%PANEL_EXE%" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy "%PANEL_SRC%" to "%PANEL_DIR%". 1>&2
    exit /b 1
)

"%REG_EXE%" add "HKLM\Software\DS-ORCA-MK3" /v PanelPath /t REG_SZ /d "%PANEL_EXE%" /f %REG_VIEW% >nul
if errorlevel 1 (
    echo [ERROR] Failed to write HKLM\Software\DS-ORCA-MK3\PanelPath. 1>&2
    exit /b 1
)

"%REG_EXE%" add "HKLM\Software\Microsoft\Windows\CurrentVersion\Run" /v "DS-ORCA MK3 Control Panel" /t REG_SZ /d "\"%PANEL_EXE%\" --minimized" /f %REG_VIEW% >nul
if errorlevel 1 (
    echo [ERROR] Failed to write HKLM\Software\Microsoft\Windows\CurrentVersion\Run autostart value. 1>&2
    exit /b 1
)

if "%NO_LAUNCH%"=="0" (
    echo Launching DS-ORCA MK3 Control Panel ^(minimized to tray^)...
    start "" "%PANEL_EXE%" --minimized
) else (
    echo [INFO] Skipping control panel launch ^(--no-launch specified^).
)

echo === DS-ORCA MK3 Driver installation completed successfully. ===
exit /b 0
