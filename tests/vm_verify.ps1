<#
.SYNOPSIS
    Automated & interactive verification harness for DS-ORCA MK3 on Windows 7 / 8.1 / 10 / 11 (x64 / x86).

.DESCRIPTION
    PowerShell 2.0+ compatible verification script designed for Windows 7 RTM (Build 7600)
    through Windows 11 (x64 and x86) under Test Signing and Driver Verifier (ds_orca_uac2.sys):
      1. Stages the 12-file dist\ds-orca-mk3-driver (with x64\ and x86\ subfolders) and test binaries to C:\Temp\ds_orca_verify.
      2. Runs architecture-appropriate ds_orca_panel.exe --self-test inside the VM.
      3. Optionally configures Driver Verifier (-SetupVerifier) and reports whether reboot is required.
      4. Runs install.bat --no-launch, verifies panel installation/registry, and launches ds_orca_panel.exe --minimized.
      5. Verifies MI_00 -> ds_orca_uac2 and MI_03 -> HidUsb via Win32_PnPEntity.
      6. Verifies WASAPI endpoints Speakers & Line (DS-ORCA MK3) and live capture packets (EP 0x81).
      7. Runs continuous WASAPI Shared playback concurrently with native ASIO (44.1/48/96 kHz) and WOW64 32-bit ASIO (on x64).
      8. Runs TerminateProcess crash-recovery test during concurrent WASAPI + ASIO streaming.
      9. Unless -NonInteractive, prompts for USB surprise unplug/replug and Sleep/Resume recovery tests.
      10. Audits verifier /query and System Event Log for bugchecks or ds_orca_uac2 errors.
      11. Unless -KeepInstalled, runs uninstall.bat and verifies panel process, directory, and registry cleanup.
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$SourceRoot = '',

    [Parameter(Mandatory = $false)]
    [string]$StageDir = 'C:\Temp\ds_orca_verify',

    [Parameter(Mandatory = $false)]
    [string]$LogPath = '',

    [Parameter(Mandatory = $false)]
    [switch]$NonInteractive,

    [Parameter(Mandatory = $false)]
    [switch]$SetupVerifier,

    [Parameter(Mandatory = $false)]
    [switch]$KeepInstalled
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrEmpty($SourceRoot)) {
    $scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
    $SourceRoot = Split-Path -Parent $scriptDir
}

$script:IsX64 = ($env:PROCESSOR_ARCHITECTURE -ieq 'AMD64') -or (-not [string]::IsNullOrEmpty($env:PROCESSOR_ARCHITEW6432))
$script:LogFiles = @()

function Initialize-Logging {
    param(
        [Parameter(Mandatory = $true)][string]$PrimaryStageDir,
        [Parameter(Mandatory = $false)][string]$ExtraLogPath
    )
    if (-not (Test-Path -LiteralPath $PrimaryStageDir)) {
        New-Item -ItemType Directory -Path $PrimaryStageDir -Force | Out-Null
    }
    $primaryLog = Join-Path $PrimaryStageDir 'vm_verify.log'
    [System.IO.File]::WriteAllText($primaryLog, '', [System.Text.Encoding]::UTF8)
    $script:LogFiles = @($primaryLog)

    if (-not [string]::IsNullOrEmpty($ExtraLogPath)) {
        $extraResolved = $ExtraLogPath
        if ($extraResolved -ne $primaryLog) {
            $parentDir = Split-Path -Parent $extraResolved
            if (-not [string]::IsNullOrEmpty($parentDir) -and -not (Test-Path -LiteralPath $parentDir)) {
                New-Item -ItemType Directory -Path $parentDir -Force | Out-Null
            }
            [System.IO.File]::WriteAllText($extraResolved, '', [System.Text.Encoding]::UTF8)
            $script:LogFiles += $extraResolved
        }
    }
}

function Write-Log {
    param(
        [Parameter(Mandatory = $true)][AllowEmptyString()][string]$Message,
        [Parameter(Mandatory = $false)][string]$Level = 'INFO',
        [Parameter(Mandatory = $false)][ConsoleColor]$Color = [ConsoleColor]::Gray
    )
    $ts = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss')
    $line = if ($Level -eq 'RAW') { $Message } else { "[$ts][$Level] $Message" }
    Write-Host $line -ForegroundColor $Color
    foreach ($lf in $script:LogFiles) {
        [System.IO.File]::AppendAllText($lf, $line + [Environment]::NewLine, [System.Text.Encoding]::UTF8)
    }
}

function Assert-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "Administrator privileges are required. Re-launch elevated PowerShell as Administrator."
    }
}

function Invoke-NativeLogged {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $false)][string[]]$Arguments = @(),
        [Parameter(Mandatory = $false)][string]$WorkingDirectory = '',
        [Parameter(Mandatory = $true)][string]$Description,
        [Parameter(Mandatory = $false)][switch]$AllowNonZero
    )
    Write-Log -Message "==> $Description" -Level 'STEP' -Color Cyan
    $prevLoc = Get-Location
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $exitCode = -1
    $lines = @()
    try {
        if (-not [string]::IsNullOrEmpty($WorkingDirectory)) {
            Set-Location -LiteralPath $WorkingDirectory
        }
        $rawOut = & $FilePath @Arguments 2>&1
        $exitCode = $LASTEXITCODE
        if ($null -ne $rawOut) {
            foreach ($item in $rawOut) {
                $lines += $item.ToString()
            }
        }
    }
    finally {
        $ErrorActionPreference = $prevPref
        Set-Location -LiteralPath $prevLoc.Path
    }

    foreach ($ln in $lines) {
        Write-Log -Message ("    " + $ln) -Level 'RAW' -Color DarkGray
    }

    if (-not $AllowNonZero -and $exitCode -ne 0) {
        throw "$Description failed with exit code $exitCode."
    }

    return @{
        ExitCode = $exitCode
        Lines    = $lines
        Text     = ($lines -join "`n")
    }
}

function Invoke-BatchLogged {
    param(
        [Parameter(Mandatory = $true)][string]$BatchPath,
        [Parameter(Mandatory = $true)][string]$WorkingDirectory,
        [Parameter(Mandatory = $true)][string]$Description,
        [Parameter(Mandatory = $false)][string]$Arguments = ''
    )
    $cmdArg = if ([string]::IsNullOrEmpty($Arguments)) { "`"$BatchPath`"" } else { "`"$BatchPath`" $Arguments" }
    return Invoke-NativeLogged `
        -FilePath 'cmd.exe' `
        -Arguments @('/d', '/c', $cmdArg) `
        -WorkingDirectory $WorkingDirectory `
        -Description $Description
}

function Stage-VerificationFiles {
    param(
        [Parameter(Mandatory = $true)][string]$SrcRoot,
        [Parameter(Mandatory = $true)][string]$DstStageDir
    )
    Write-Log -Message "Staging verification payload from '$SrcRoot' to '$DstStageDir'..." -Level 'STEP' -Color Cyan

    $srcDist = Join-Path $SrcRoot 'dist\ds-orca-mk3-driver'
    $dstDist = Join-Path $DstStageDir 'dist\ds-orca-mk3-driver'

    $srcTools = @()
    $dstTools = @()
    $srcAsio64 = Join-Path $SrcRoot 'build\asio_host_test64.exe'
    $srcAsio32 = Join-Path $SrcRoot 'build\asio_host_test32.exe'
    $srcWasapi64 = Join-Path $SrcRoot 'build\wasapi_player64.exe'
    $srcWasapi32 = Join-Path $SrcRoot 'build\wasapi_player32.exe'

    $dstAsio64 = Join-Path $DstStageDir 'asio_host_test64.exe'
    $dstAsio32 = Join-Path $DstStageDir 'asio_host_test32.exe'
    $dstWasapi64 = Join-Path $DstStageDir 'wasapi_player64.exe'
    $dstWasapi32 = Join-Path $DstStageDir 'wasapi_player32.exe'

    if ($script:IsX64) {
        $srcTools = @($srcAsio64, $srcAsio32, $srcWasapi64)
        $dstTools = @($dstAsio64, $dstAsio32, $dstWasapi64)
    } else {
        $srcTools = @($srcAsio32, $srcWasapi32)
        $dstTools = @($dstAsio32, $dstWasapi32)
    }

    $resolvedSrc = (Resolve-Path -LiteralPath $SrcRoot).ProviderPath.TrimEnd('\')
    $resolvedDst = (Resolve-Path -LiteralPath $DstStageDir).ProviderPath.TrimEnd('\')

    if ($resolvedSrc -ieq $resolvedDst) {
        Write-Log -Message "Running directly from stage directory; verifying staged files..." -Level 'INFO'
    } else {
        if (-not (Test-Path -LiteralPath $srcDist)) {
            throw "Missing required source artifact: $srcDist (run scripts\build_dist.ps1 first)."
        }
        foreach ($reqPath in $srcTools) {
            if (-not (Test-Path -LiteralPath $reqPath)) {
                throw "Missing required source artifact: $reqPath (run scripts\build_dist.ps1 first)."
            }
        }
        if (Test-Path -LiteralPath $dstDist) {
            Remove-Item -LiteralPath $dstDist -Recurse -Force
        }
        New-Item -ItemType Directory -Path $dstDist -Force | Out-Null
        Copy-Item -Path (Join-Path $srcDist '*') -Destination $dstDist -Recurse -Force
        for ($i = 0; $i -lt $srcTools.Count; $i++) {
            Copy-Item -LiteralPath $srcTools[$i] -Destination $dstTools[$i] -Force
        }
    }

    $requiredStaged = @(
        (Join-Path $dstDist 'install.bat'),
        (Join-Path $dstDist 'uninstall.bat'),
        (Join-Path $dstDist 'ds_orca_uac2.inf'),
        (Join-Path $dstDist 'ds_orca_uac2.cat'),
        (Join-Path $dstDist 'ds_orca_asio64.dll'),
        (Join-Path $dstDist 'ds_orca_asio32.dll'),
        (Join-Path $dstDist 'ds_orca_test_root.cer'),
        (Join-Path $dstDist 'ds_orca_test_root_sha1.cer'),
        (Join-Path $dstDist 'x64\ds_orca_uac2.sys'),
        (Join-Path $dstDist 'x64\ds_orca_panel.exe'),
        (Join-Path $dstDist 'x86\ds_orca_uac2.sys'),
        (Join-Path $dstDist 'x86\ds_orca_panel.exe')
    ) + $dstTools
    foreach ($f in $requiredStaged) {
        if (-not (Test-Path -LiteralPath $f)) {
            throw "Missing staged artifact: $f"
        }
    }

    Write-Log -Message "[PASS] Staged 12-file driver bundle and verification EXEs to $DstStageDir" -Level 'PASS' -Color Green
    if ($script:IsX64) {
        return @{
            DistDir    = $dstDist
            InstallBat = (Join-Path $dstDist 'install.bat')
            UninstBat  = (Join-Path $dstDist 'uninstall.bat')
            PanelExe   = (Join-Path $dstDist 'x64\ds_orca_panel.exe')
            AsioNative = $dstAsio64
            AsioWow64  = $dstAsio32
            WasapiExe  = $dstWasapi64
        }
    } else {
        return @{
            DistDir    = $dstDist
            InstallBat = (Join-Path $dstDist 'install.bat')
            UninstBat  = (Join-Path $dstDist 'uninstall.bat')
            PanelExe   = (Join-Path $dstDist 'x86\ds_orca_panel.exe')
            AsioNative = $dstAsio32
            AsioWow64  = $null
            WasapiExe  = $dstWasapi32
        }
    }
}

function Open-LocalMachineRegistryRoot {
    $hasRegistryView = $null -ne ('Microsoft.Win32.RegistryView' -as [type])
    if ($hasRegistryView) {
        $regView = if ($script:IsX64) {
            [Microsoft.Win32.RegistryView]::Registry64
        } else {
            [Microsoft.Win32.RegistryView]::Registry32
        }
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
            [Microsoft.Win32.RegistryHive]::LocalMachine,
            $regView)
        return @{
            Key            = $key
            CloseOnDispose = $true
        }
    }
    return @{
        Key            = [Microsoft.Win32.Registry]::LocalMachine
        CloseOnDispose = $false
    }
}

function Test-PanelInstalled {
    $progFilesNative = if ($script:IsX64 -and -not [string]::IsNullOrEmpty($env:ProgramW6432)) { $env:ProgramW6432 } else { $env:ProgramFiles }
    $expectedPanelExe = Join-Path $progFilesNative 'DS-ORCA MK3\ds_orca_panel.exe'
    if (-not (Test-Path -LiteralPath $expectedPanelExe)) {
        throw "Control panel executable not installed at $expectedPanelExe"
    }

    $regHandle = Open-LocalMachineRegistryRoot
    $hklm = $regHandle.Key
    try {
        $appKey = $hklm.OpenSubKey('Software\DS-ORCA-MK3', $false)
        if ($null -eq $appKey) {
            throw "Missing HKLM\Software\DS-ORCA-MK3 registry key."
        }
        $panelPathVal = $appKey.GetValue('PanelPath')
        $appKey.Close()
        if ($panelPathVal -ine $expectedPanelExe) {
            throw "HKLM\Software\DS-ORCA-MK3\PanelPath mismatch: got '$panelPathVal', expected '$expectedPanelExe'."
        }

        $runKey = $hklm.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Run', $false)
        if ($null -eq $runKey) {
            throw "Missing HKLM\Software\Microsoft\Windows\CurrentVersion\Run registry key."
        }
        $runVal = $runKey.GetValue('DS-ORCA MK3 Control Panel')
        $runKey.Close()
        $expectedRun = "`"$expectedPanelExe`" --minimized"
        if ($runVal -ine $expectedRun) {
            throw "Run autostart value mismatch: got '$runVal', expected '$expectedRun'."
        }
    }
    finally {
        if ($regHandle.CloseOnDispose) {
            $hklm.Close()
        }
    }

    Write-Log -Message "[PASS] Panel installed at '$expectedPanelExe' with PanelPath and Run autostart registered" -Level 'PASS' -Color Green
    return $expectedPanelExe
}

function Test-PanelUninstalled {
    $progFilesNative = if ($script:IsX64 -and -not [string]::IsNullOrEmpty($env:ProgramW6432)) { $env:ProgramW6432 } else { $env:ProgramFiles }
    $panelDir = Join-Path $progFilesNative 'DS-ORCA MK3'
    if (Test-Path -LiteralPath $panelDir) {
        throw "Control panel directory still exists after uninstall: $panelDir"
    }
    $running = @(Get-Process -Name 'ds_orca_panel' -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        $pids = ($running | ForEach-Object { $_.Id }) -join ', '
        throw "ds_orca_panel.exe process still running after uninstall (PIDs: $pids)."
    }

    $regHandle = Open-LocalMachineRegistryRoot
    $hklm = $regHandle.Key
    try {
        $appKey = $hklm.OpenSubKey('Software\DS-ORCA-MK3', $false)
        if ($null -ne $appKey) {
            $appKey.Close()
            throw "HKLM\Software\DS-ORCA-MK3 registry key still exists after uninstall."
        }
        $runKey = $hklm.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Run', $false)
        if ($null -ne $runKey) {
            $runVal = $runKey.GetValue('DS-ORCA MK3 Control Panel')
            $runKey.Close()
            if ($null -ne $runVal) {
                throw "Run autostart value 'DS-ORCA MK3 Control Panel' still exists after uninstall."
            }
        }
    }
    finally {
        if ($regHandle.CloseOnDispose) {
            $hklm.Close()
        }
    }

    Write-Log -Message "[PASS] Control panel stopped, directory '$panelDir' deleted, and registry entries removed" -Level 'PASS' -Color Green
}

function Get-DsOrcaPnpState {
    $all = @(Get-WmiObject -Class Win32_PnPEntity -Filter "DeviceID LIKE 'USB\\VID_0D8C&PID_0270%'")
    $mi00 = $null
    $mi03 = $null
    foreach ($dev in $all) {
        if ($dev.DeviceID -like 'USB\VID_0D8C&PID_0270&MI_00*') {
            $mi00 = $dev
        } elseif ($dev.DeviceID -like 'USB\VID_0D8C&PID_0270&MI_03*') {
            $mi03 = $dev
        }
    }
    return @{
        All  = $all
        Mi00 = $mi00
        Mi03 = $mi03
    }
}

function Wait-DsOrcaPnpReady {
    param(
        [Parameter(Mandatory = $false)][int]$TimeoutSeconds = 15
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $lastState = $null
    while ((Get-Date) -lt $deadline) {
        $st = Get-DsOrcaPnpState
        $lastState = $st
        if ($null -ne $st.Mi00 -and $null -ne $st.Mi03) {
            $mi00Ok = ($st.Mi00.Service -ieq 'ds_orca_uac2') -and ($st.Mi00.ConfigManagerErrorCode -eq 0) -and ($st.Mi00.Status -ieq 'OK')
            $mi03Ok = ($st.Mi03.Service -ieq 'HidUsb') -and ($st.Mi03.ConfigManagerErrorCode -eq 0) -and ($st.Mi03.Status -ieq 'OK')
            if ($mi00Ok -and $mi03Ok) {
                Write-Log -Message ("[PASS] PnP MI_00 bound: Service={0}, Status={1}, Err={2}, Id={3}" -f $st.Mi00.Service, $st.Mi00.Status, $st.Mi00.ConfigManagerErrorCode, $st.Mi00.DeviceID) -Level 'PASS' -Color Green
                Write-Log -Message ("[PASS] PnP MI_03 bound: Service={0}, Status={1}, Err={2}, Id={3}" -f $st.Mi03.Service, $st.Mi03.Status, $st.Mi03.ConfigManagerErrorCode, $st.Mi03.DeviceID) -Level 'PASS' -Color Green
                return
            }
        }
        Start-Sleep -Milliseconds 500
    }

    Write-Log -Message "PnP timeout details for USB\VID_0D8C&PID_0270:" -Level 'ERROR' -Color Red
    if ($null -ne $lastState -and $lastState.All.Count -gt 0) {
        foreach ($dev in $lastState.All) {
            Write-Log -Message ("  DeviceID={0} Service={1} Status={2} ConfigMgrErr={3} Name={4}" -f $dev.DeviceID, $dev.Service, $dev.Status, $dev.ConfigManagerErrorCode, $dev.Name) -Level 'ERROR' -Color Red
        }
        throw "PnP verification failed: expected MI_00 -> ds_orca_uac2 and MI_03 -> HidUsb with Status=OK."
    } else {
        Write-Log -Message "  No USB\VID_0D8C&PID_0270 Win32_PnPEntity instances found. Check VMware USB passthrough." -Level 'ERROR' -Color Red
        throw "PnP verification failed: DS-ORCA MK3 USB device (USB\VID_0D8C&PID_0270) is not attached to the VM. Connect the USB device in VMware Removable Devices and retry."
    }
}

function Clear-PreExistingDriverPackages {
    Write-Log -Message "==> Checking pnputil -e for previously published DS-ORCA / Dolphin Sound packages..." -Level 'STEP' -Color Cyan
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $pnpLines = @()
    try {
        $rawPnp = & pnputil.exe -e 2>&1
        if ($null -ne $rawPnp) {
            foreach ($item in $rawPnp) {
                $pnpLines += $item.ToString()
            }
        }
    }
    finally {
        $ErrorActionPreference = $prevPref
    }

    $matchingOems = New-Object System.Collections.Generic.List[string]
    $currentOem = $null
    $currentBlockMatches = $false
    foreach ($ln in $pnpLines) {
        if ($ln -match '^\s*$') {
            if ($currentOem -and $currentBlockMatches -and -not $matchingOems.Contains($currentOem)) {
                $matchingOems.Add($currentOem)
            }
            $currentOem = $null
            $currentBlockMatches = $false
            continue
        }
        if ($ln -match '(oem\d+\.inf)') {
            if ($currentOem -and $currentBlockMatches -and -not $matchingOems.Contains($currentOem)) {
                $matchingOems.Add($currentOem)
            }
            $currentOem = $matches[1].ToLowerInvariant()
            $currentBlockMatches = $false
        }
        if ($ln -match 'Dolphin Sound|DS-ORCA|ds_orca_uac2') {
            $currentBlockMatches = $true
        }
    }
    if ($currentOem -and $currentBlockMatches -and -not $matchingOems.Contains($currentOem)) {
        $matchingOems.Add($currentOem)
    }

    $infDir = Join-Path $env:SystemRoot 'INF'
    if (Test-Path -LiteralPath $infDir) {
        $infMatches = @(Get-ChildItem -LiteralPath $infDir -Filter 'oem*.inf' -ErrorAction SilentlyContinue |
            Where-Object { -not $_.PSIsContainer } |
            Select-String -Pattern 'ds_orca_uac2\.sys|Dolphin Sound' -List -ErrorAction SilentlyContinue)
        foreach ($m in $infMatches) {
            $oemName = $m.Filename.ToLowerInvariant()
            if (-not $matchingOems.Contains($oemName)) {
                $matchingOems.Add($oemName)
            }
        }
    }

    if ($matchingOems.Count -eq 0) {
        Write-Log -Message "[INFO] No pre-existing DS-ORCA / Dolphin Sound OEM packages found in Driver Store." -Level 'INFO'
        return
    }

    Write-Log -Message ("Pre-existing DS-ORCA / Dolphin Sound Driver Store package(s) found: {0}; uninstalling via pnputil -f -d..." -f ($matchingOems -join ', ')) -Level 'INFO' -Color Yellow
    foreach ($oem in $matchingOems) {
        $del = Invoke-NativeLogged -FilePath 'pnputil.exe' -Arguments @('-f', '-d', $oem) -Description "Pre-uninstall existing Driver Store package $oem" -AllowNonZero
        if ($del.ExitCode -ne 0) {
            Write-Log -Message "[WARN] pnputil -f -d $oem exited with code $($del.ExitCode)." -Level 'WARN' -Color Yellow
        } else {
            Write-Log -Message "[PASS] Pre-uninstalled existing OEM package $oem" -Level 'PASS' -Color Green
        }
    }
    Start-Sleep -Seconds 3
}

function Wait-WasapiEndpointsActive {
    param(
        [Parameter(Mandatory = $true)][string]$WasapiExe,
        [Parameter(Mandatory = $false)][int]$TimeoutSeconds = 15
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $lastRes = $null
    while ((Get-Date) -lt $deadline) {
        $res = Invoke-NativeLogged -FilePath $WasapiExe -Arguments @('--check-endpoints') -Description 'Check WASAPI DS-ORCA MK3 endpoints' -AllowNonZero
        $lastRes = $res
        if ($res.ExitCode -eq 0) {
            Write-Log -Message "[PASS] WASAPI Speakers and Line endpoints active" -Level 'PASS' -Color Green
            return
        }
        Start-Sleep -Seconds 1
    }
    throw "WASAPI endpoints did not become active within ${TimeoutSeconds}s (last exit=$($lastRes.ExitCode))."
}

function Start-BackgroundWasapiPlay {
    param(
        [Parameter(Mandatory = $true)][string]$WasapiExe,
        [Parameter(Mandatory = $true)][int]$Seconds,
        [Parameter(Mandatory = $true)][string]$Tag,
        [Parameter(Mandatory = $true)][string]$WorkDir
    )
    $readyFile = Join-Path $WorkDir ("wasapi_ready_{0}.txt" -f $Tag)
    $outLog = Join-Path $WorkDir ("wasapi_play_{0}.out.log" -f $Tag)
    $errLog = Join-Path $WorkDir ("wasapi_play_{0}.err.log" -f $Tag)
    foreach ($f in @($readyFile, $outLog, $errLog)) {
        if (Test-Path -LiteralPath $f) {
            Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue
        }
    }

    $wasapiLeaf = Split-Path -Leaf $WasapiExe
    Write-Log -Message "Starting background $wasapiLeaf --play --seconds $Seconds ($Tag)..." -Level 'STEP' -Color Cyan
    $proc = Start-Process `
        -FilePath $WasapiExe `
        -ArgumentList @('--play', '--seconds', "$Seconds", '--ready-file', "`"$readyFile`"") `
        -WorkingDirectory $WorkDir `
        -RedirectStandardOutput $outLog `
        -RedirectStandardError $errLog `
        -NoNewWindow `
        -PassThru
    $null = $proc.Handle

    $deadline = (Get-Date).AddSeconds(10)
    while ((Get-Date) -lt $deadline) {
        if ($proc.HasExited) {
            $errText = if (Test-Path -LiteralPath $errLog) { [System.IO.File]::ReadAllText($errLog) } else { '' }
            $outText = if (Test-Path -LiteralPath $outLog) { [System.IO.File]::ReadAllText($outLog) } else { '' }
            throw "Background WASAPI playback ($Tag) exited prematurely (exit=$($proc.ExitCode)):`n$outText`n$errText"
        }
        if (Test-Path -LiteralPath $readyFile) {
            Write-Log -Message "[INFO] Background WASAPI playback ($Tag, PID=$($proc.Id)) is actively streaming." -Level 'INFO'
            return @{
                Process   = $proc
                ReadyFile = $readyFile
                OutLog    = $outLog
                ErrLog    = $errLog
            }
        }
        Start-Sleep -Milliseconds 100
    }

    if (-not $proc.HasExited) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
    }
    throw "Timed out waiting for background WASAPI playback ($Tag) to enter streaming state."
}

function Complete-BackgroundWasapiPlay {
    param(
        [Parameter(Mandatory = $true)]$HandleObj,
        [Parameter(Mandatory = $true)][int]$TimeoutMs,
        [Parameter(Mandatory = $true)][string]$Tag
    )
    $proc = $HandleObj.Process
    if (-not $proc.HasExited) {
        Write-Log -Message "Waiting for background WASAPI playback ($Tag) to finish..." -Level 'INFO'
        $exited = $proc.WaitForExit($TimeoutMs)
        if (-not $exited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            throw "Background WASAPI playback ($Tag) timed out after ${TimeoutMs}ms."
        }
    }

    foreach ($logFile in @($HandleObj.OutLog, $HandleObj.ErrLog)) {
        if (Test-Path -LiteralPath $logFile) {
            $lines = Get-Content -LiteralPath $logFile -ErrorAction SilentlyContinue
            foreach ($ln in $lines) {
                Write-Log -Message ("    [wasapi:$Tag] $ln") -Level 'RAW' -Color DarkGray
            }
        }
    }

    if ($proc.ExitCode -ne 0) {
        throw "Background WASAPI playback ($Tag) failed with exit code $($proc.ExitCode)."
    }
    Write-Log -Message "[PASS] Background WASAPI playback ($Tag) stayed uninterrupted and exited 0" -Level 'PASS' -Color Green
}

function Stop-BackgroundProcessSafe {
    param($HandleObj)
    if ($null -eq $HandleObj -or $null -eq $HandleObj.Process) {
        return
    }
    $p = $HandleObj.Process
    if (-not $p.HasExited) {
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
        $null = $p.WaitForExit(5000)
    }
}

function Invoke-VerifierConfigure {
    Write-Log -Message "Configuring Driver Verifier standard flags on ds_orca_uac2.sys..." -Level 'STEP' -Color Cyan
    $null = Invoke-NativeLogged -FilePath 'verifier.exe' -Arguments @('/query') -Description 'Query current Driver Verifier status' -AllowNonZero

    $cfg = Invoke-NativeLogged -FilePath 'verifier.exe' -Arguments @('/standard', '/driver', 'ds_orca_uac2.sys') -Description 'Run verifier /standard /driver ds_orca_uac2.sys' -AllowNonZero
    $null = Invoke-NativeLogged -FilePath 'verifier.exe' -Arguments @('/querysettings') -Description 'Query configured Driver Verifier registry settings' -AllowNonZero
    $null = Invoke-NativeLogged -FilePath 'verifier.exe' -Arguments @('/query') -Description 'Query runtime Driver Verifier status' -AllowNonZero

    $rebootRequired = ($cfg.ExitCode -eq 2) -or ($cfg.Text -match 'restart|reboot')
    if ($cfg.ExitCode -ne 0 -and $cfg.ExitCode -ne 2) {
        throw "verifier /standard /driver ds_orca_uac2.sys failed with unexpected exit code $($cfg.ExitCode)."
    }

    if ($rebootRequired) {
        Write-Log -Message "Driver Verifier Reboot Required: YES" -Level 'WARN' -Color Yellow
        Write-Log -Message "Run 'shutdown /r /t 0' to activate Driver Verifier on ds_orca_uac2.sys, then re-run tests\vm_verify.ps1." -Level 'WARN' -Color Yellow
        return $true
    } else {
        Write-Log -Message "Driver Verifier Reboot Required: NO (settings unchanged / already active since last boot)" -Level 'PASS' -Color Green
        return $false
    }
}

function Invoke-EventLogAndVerifierAudit {
    param(
        [Parameter(Mandatory = $true)][datetime]$SinceTime
    )
    $vq = Invoke-NativeLogged -FilePath 'verifier.exe' -Arguments @('/query') -Description 'Audit Driver Verifier /query' -AllowNonZero
    if ($vq.Text -match 'ds_orca_uac2\.sys') {
        Write-Log -Message "[PASS] Driver Verifier confirmed active on ds_orca_uac2.sys" -Level 'PASS' -Color Green
    } else {
        Write-Log -Message "[WARN] ds_orca_uac2.sys is not currently listed in verifier /query (pass -SetupVerifier and reboot to enable)." -Level 'WARN' -Color Yellow
    }

    Write-Log -Message "==> Auditing System Event Log since $($SinceTime.ToString('yyyy-MM-dd HH:mm:ss'))" -Level 'STEP' -Color Cyan
    $events = @(Get-EventLog -LogName System -After $SinceTime -ErrorAction SilentlyContinue)
    $badEvents = @()
    foreach ($ev in $events) {
        $isBugCheck = ($ev.EventID -eq 1001 -and ($ev.Source -match 'BugCheck|WER-SystemErrorReporting'))
        $isPowerCrash = ($ev.EventID -eq 41 -and $ev.Source -match 'Kernel-Power')
        $isDriverErr = (($ev.Source -match 'ds_orca') -and ($ev.EntryType -eq 'Error'))
        $isMsgDriverErr = (($ev.EntryType -eq 'Error' -or $ev.EntryType -eq 'FailureAudit') -and ($ev.Message -match 'ds_orca_uac2|BugCheck'))
        if ($isBugCheck -or $isPowerCrash -or $isDriverErr -or $isMsgDriverErr) {
            $badEvents += $ev
        }
    }

    Write-Log -Message "[INFO] Inspected $($events.Count) System event(s); suspicious bugcheck/driver errors = $($badEvents.Count)" -Level 'INFO'
    if ($badEvents.Count -gt 0) {
        foreach ($b in $badEvents) {
            Write-Log -Message ("  [EVENT FAIL] Time={0} ID={1} Source={2} Type={3} Msg={4}" -f $b.TimeGenerated, $b.EventID, $b.Source, $b.EntryType, ($b.Message -replace '\r?\n', ' ')) -Level 'ERROR' -Color Red
        }
        throw "System Event Log audit detected $($badEvents.Count) bugcheck or ds_orca_uac2 error event(s)."
    }
    Write-Log -Message "[PASS] Zero BugCheck (1001) or ds_orca_uac2 driver errors in System Event Log" -Level 'PASS' -Color Green
}

$bgPlay1 = $null
$bgPlay2 = $null
$bgPlay3 = $null
$panelProc = $null
$runStartTime = Get-Date

try {
    Assert-Administrator
    if ($script:IsX64 -and ([IntPtr]::Size -ne 8)) {
        throw "32-bit WOW64 PowerShell detected on a 64-bit OS. Re-run using native 64-bit PowerShell: %SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
    }
    Initialize-Logging -PrimaryStageDir $StageDir -ExtraLogPath $LogPath

    $archLabel = if ($script:IsX64) { 'x64' } else { 'x86' }
    Write-Log -Message "=== DS-ORCA MK3 Windows 7 / 8.1 / 10 / 11 (x64 / x86) Verification Harness ===" -Level 'INFO' -Color White
    Write-Log -Message ("Arch={0} PowerShell={1} OS={2} StageDir={3} NonInteractive={4}" -f $archLabel, $PSVersionTable.PSVersion, [System.Environment]::OSVersion.VersionString, $StageDir, [bool]$NonInteractive) -Level 'INFO'

    # Check Test Signing status
    $bcd = Invoke-NativeLogged -FilePath 'bcdedit.exe' -Arguments @('/enum', '{current}') -Description 'Check bcdedit testsigning state' -AllowNonZero
    if ($bcd.Text -match 'testsigning\s+Yes') {
        Write-Log -Message "[PASS] bcdedit testsigning = Yes" -Level 'PASS' -Color Green
    } elseif (-not $script:IsX64) {
        Write-Log -Message "[INFO] bcdedit testsigning != Yes (not required on 32-bit x86 once root cert is trusted)." -Level 'INFO' -Color Cyan
    } else {
        Write-Log -Message "[WARN] bcdedit testsigning does NOT appear to be Yes; driver load may fail." -Level 'WARN' -Color Yellow
    }

    if ($SetupVerifier) {
        $needReboot = Invoke-VerifierConfigure
        if ($needReboot) {
            Write-Log -Message "Exiting cleanly after configuring Driver Verifier (reboot required before live verification)." -Level 'INFO' -Color Yellow
            exit 0
        }
    }

    $staged = Stage-VerificationFiles -SrcRoot $SourceRoot -DstStageDir $StageDir

    Invoke-NativeLogged -FilePath $staged.PanelExe -Arguments @('--self-test') -Description 'Run ds_orca_panel.exe --self-test' | Out-Null
    Write-Log -Message "[PASS] ds_orca_panel.exe --self-test passed" -Level 'PASS' -Color Green

    # 0. Pre-uninstall any previously published DS-ORCA / Dolphin Sound OEM package so fresh DriverVer 1.2.5.0 .sys is always installed
    Clear-PreExistingDriverPackages

    # 1. Offline Install & PnP Check
    Invoke-BatchLogged -BatchPath $staged.InstallBat -WorkingDirectory $staged.DistDir -Arguments '--no-launch' -Description 'Run offline install.bat --no-launch' | Out-Null
    $installedPanelExe = Test-PanelInstalled
    $panelProc = Start-Process -FilePath $installedPanelExe -ArgumentList @('--minimized') -PassThru
    Start-Sleep -Milliseconds 500
    if ($panelProc.HasExited) {
        throw "ds_orca_panel.exe --minimized exited prematurely with code $($panelProc.ExitCode)."
    }
    Write-Log -Message "[PASS] ds_orca_panel.exe --minimized running (PID=$($panelProc.Id)) during live audio verification" -Level 'PASS' -Color Green
    Wait-DsOrcaPnpReady -TimeoutSeconds 15

    # 2. WASAPI Endpoints & Live Capture Packet Check (EP 0x81)
    Wait-WasapiEndpointsActive -WasapiExe $staged.WasapiExe -TimeoutSeconds 15
    Invoke-NativeLogged -FilePath $staged.WasapiExe -Arguments @('--verify-capture-live', '--seconds', '2') -Description 'Verify live WASAPI capture packets on Line (DS-ORCA MK3)' | Out-Null
    Write-Log -Message "[PASS] Live capture packets verified (no EP 0x81 stall)" -Level 'PASS' -Color Green

    # 3. Multi-Client Concurrent WASAPI Shared + ASIO (44.1 / 48 / 96 kHz + 32-bit WOW64 on x64)
    $bgPlay1 = Start-BackgroundWasapiPlay -WasapiExe $staged.WasapiExe -Seconds 45 -Tag 'multiclient' -WorkDir $StageDir
    $asioCases = @(
        @{ Exe = $staged.AsioNative; Args = @('--live', '--rate', '44100', '--buffer', '256', '--no-panel'); Desc = "ASIO $archLabel live @ 44100 Hz (concurrent with WASAPI)" },
        @{ Exe = $staged.AsioNative; Args = @('--live', '--rate', '48000', '--buffer', '256', '--no-panel'); Desc = "ASIO $archLabel live @ 48000 Hz (concurrent with WASAPI)" },
        @{ Exe = $staged.AsioNative; Args = @('--live', '--rate', '96000', '--buffer', '256', '--no-panel'); Desc = "ASIO $archLabel live @ 96000 Hz (concurrent with WASAPI)" }
    )
    if ($null -ne $staged.AsioWow64) {
        $asioCases += @{ Exe = $staged.AsioWow64; Args = @('--live', '--rate', '48000', '--buffer', '256', '--no-panel'); Desc = 'ASIO x86 WOW64 live @ 48000 Hz (concurrent with WASAPI)' }
    }
    foreach ($case in $asioCases) {
        if ($bgPlay1.Process.HasExited) {
            throw "Background WASAPI playback stopped unexpectedly before $($case.Desc) (exit=$($bgPlay1.Process.ExitCode))."
        }
        Invoke-NativeLogged -FilePath $case.Exe -Arguments $case.Args -Description $case.Desc | Out-Null
        if ($bgPlay1.Process.HasExited) {
            throw "Background WASAPI playback exited/interrupted during $($case.Desc) (exit=$($bgPlay1.Process.ExitCode))."
        }
        Write-Log -Message "[PASS] $($case.Desc) passed while WASAPI stayed alive" -Level 'PASS' -Color Green
    }
    Complete-BackgroundWasapiPlay -HandleObj $bgPlay1 -TimeoutMs 60000 -Tag 'multiclient'
    $bgPlay1 = $null

    # 4. Crash Recovery Test (Review Focus #1: TerminateProcess on ASIO host mid-stream)
    $bgPlay2 = Start-BackgroundWasapiPlay -WasapiExe $staged.WasapiExe -Seconds 30 -Tag 'crashrec' -WorkDir $StageDir
    $crashOutLog = Join-Path $StageDir 'asio_crash.out.log'
    $crashErrLog = Join-Path $StageDir 'asio_crash.err.log'
    foreach ($f in @($crashOutLog, $crashErrLog)) {
        if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue }
    }

    $nativeAsioLeaf = Split-Path -Leaf $staged.AsioNative
    Write-Log -Message "==> Launch $nativeAsioLeaf --live --rate 48000 --hold 10000 --no-panel (will TerminateProcess)" -Level 'STEP' -Color Cyan
    $crashProc = Start-Process `
        -FilePath $staged.AsioNative `
        -ArgumentList @('--live', '--rate', '48000', '--hold', '10000', '--no-panel') `
        -WorkingDirectory $StageDir `
        -RedirectStandardOutput $crashOutLog `
        -RedirectStandardError $crashErrLog `
        -NoNewWindow `
        -PassThru
    $null = $crashProc.Handle

    Start-Sleep -Seconds 2
    if ($crashProc.HasExited) {
        throw "Crash-test target $nativeAsioLeaf exited prematurely before kill (exit=$($crashProc.ExitCode))."
    }
    if ($bgPlay2.Process.HasExited) {
        throw "Background WASAPI playback stopped before ASIO TerminateProcess kill."
    }

    Write-Log -Message "Force-killing $nativeAsioLeaf PID=$($crashProc.Id) via Stop-Process -Force..." -Level 'INFO' -Color Yellow
    Stop-Process -Id $crashProc.Id -Force
    $null = $crashProc.WaitForExit(5000)

    Start-Sleep -Seconds 1
    if ($bgPlay2.Process.HasExited) {
        throw "Background WASAPI playback died after ASIO TerminateProcess (exit=$($bgPlay2.Process.ExitCode))."
    }
    Write-Log -Message "[PASS] WASAPI playback survived ASIO host TerminateProcess cleanly" -Level 'PASS' -Color Green

    Invoke-NativeLogged -FilePath $staged.AsioNative -Arguments @('--live', '--rate', '48000', '--no-panel') -Description 'Immediate ASIO reconnect after TerminateProcess' | Out-Null
    Write-Log -Message "[PASS] Immediate ASIO reconnect succeeded after crash cleanup" -Level 'PASS' -Color Green

    Complete-BackgroundWasapiPlay -HandleObj $bgPlay2 -TimeoutMs 45000 -Tag 'crashrec'
    $bgPlay2 = $null

    # 5. Interactive USB Surprise Removal & Sleep/Resume Verification
    if ($NonInteractive) {
        Write-Log -Message "[SKIP] Interactive USB hot-unplug and Sleep/Resume tests skipped (-NonInteractive)." -Level 'SKIP' -Color Yellow
    } else {
        Write-Log -Message "==> Interactive Test A: USB Surprise Removal & Reconnect (Review Focus #2)" -Level 'STEP' -Color Cyan
        $bgPlay3 = Start-BackgroundWasapiPlay -WasapiExe $staged.WasapiExe -Seconds 45 -Tag 'unplug' -WorkDir $StageDir
        Read-Host "ACTION REQUIRED: Disconnect DS-ORCA MK3 USB device (VMware Removable Devices -> Disconnect) while audio plays, then press ENTER"
        Stop-BackgroundProcessSafe -HandleObj $bgPlay3
        $bgPlay3 = $null

        Start-Sleep -Seconds 2
        $afterUnplug = Get-DsOrcaPnpState
        if ($null -ne $afterUnplug.Mi00) {
            Write-Log -Message "[WARN] MI_00 PnP entity still present after disconnect prompt ($($afterUnplug.Mi00.Status))." -Level 'WARN' -Color Yellow
        } else {
            Write-Log -Message "[PASS] USB surprise disconnect processed cleanly with zero BSOD" -Level 'PASS' -Color Green
        }

        Read-Host "ACTION REQUIRED: Reconnect DS-ORCA MK3 USB device, wait 3 seconds for Windows detection, then press ENTER"
        Wait-DsOrcaPnpReady -TimeoutSeconds 15
        Wait-WasapiEndpointsActive -WasapiExe $staged.WasapiExe -TimeoutSeconds 15
        Invoke-NativeLogged -FilePath $staged.WasapiExe -Arguments @('--verify-capture-live', '--seconds', '2') -Description 'Post-reconnect live capture verification' | Out-Null
        Invoke-NativeLogged -FilePath $staged.AsioNative -Arguments @('--live', '--rate', '48000', '--no-panel') -Description 'Post-reconnect ASIO live check' | Out-Null
        Write-Log -Message "[PASS] Post-reconnect audio & ASIO recovery verified" -Level 'PASS' -Color Green

        Write-Log -Message "==> Interactive Test B: Sleep / Resume Persistence" -Level 'STEP' -Color Cyan
        Read-Host "ACTION REQUIRED: Put the VM/system to Sleep (or VMware Suspend -> Resume), wake it back up, then press ENTER"
        Wait-DsOrcaPnpReady -TimeoutSeconds 15
        Wait-WasapiEndpointsActive -WasapiExe $staged.WasapiExe -TimeoutSeconds 15
        Invoke-NativeLogged -FilePath $staged.WasapiExe -Arguments @('--verify-capture-live', '--seconds', '2') -Description 'Post-resume live capture verification' | Out-Null
        Invoke-NativeLogged -FilePath $staged.AsioNative -Arguments @('--live', '--rate', '48000', '--no-panel') -Description 'Post-resume ASIO live check' | Out-Null
        Write-Log -Message "[PASS] Post-sleep/resume audio & ASIO recovery verified" -Level 'PASS' -Color Green
    }

    # 6. Driver Verifier & System Event Log Audit
    Invoke-EventLogAndVerifierAudit -SinceTime $runStartTime

    # 7. Optional Uninstall
    if ($KeepInstalled) {
        Write-Log -Message "[SKIP] Leaving driver installed (-KeepInstalled specified)." -Level 'SKIP' -Color Yellow
    } else {
        Invoke-BatchLogged -BatchPath $staged.UninstBat -WorkingDirectory $staged.DistDir -Description 'Run offline uninstall.bat' | Out-Null
        Test-PanelUninstalled
        $panelProc = $null
        Write-Log -Message "[PASS] Offline uninstall.bat completed cleanly" -Level 'PASS' -Color Green
    }

    Write-Log -Message "=== ALL VM VERIFICATION CHECKS PASSED ===" -Level 'PASS' -Color Green
    exit 0
}
catch {
    Write-Log -Message ("VM VERIFICATION FAILED: " + $_.Exception.Message) -Level 'ERROR' -Color Red
    exit 1
}
finally {
    Stop-BackgroundProcessSafe -HandleObj $bgPlay1
    Stop-BackgroundProcessSafe -HandleObj $bgPlay2
    Stop-BackgroundProcessSafe -HandleObj $bgPlay3
    if ($null -ne $panelProc -and -not $KeepInstalled) {
        Stop-BackgroundProcessSafe -HandleObj @{ Process = $panelProc }
    }
}
