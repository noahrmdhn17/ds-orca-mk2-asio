<#
.SYNOPSIS
    Builds, audits, packages, and dual-signs (SHA-1 + SHA-256) the DS-ORCA MK3 offline driver bundle.

.DESCRIPTION
    End-to-end airgap-friendly distribution pipeline for Windows Vista SP2 / 7 / 8.1 / 10 / 11 (x64 & x86):
      1. Builds dual-arch kernel drivers (x64 & x86 WDM), dual-arch ASIO DLLs + test hosts,
         dual-arch tray control panels, dual-arch wasapi_player tools, and test_core64/32.exe.
      2. Runs test_core64/32, asio_host_test64/32 --unit, wasapi_player64/32 --self-test,
         and x64/Win32 ds_orca_panel --self-test.
      3. Runs check_win81_imports.py --self-test, kernel 6.0 audits on both x64 and x86 .sys,
         and --usermode audits on both ASIO DLLs and both control panel EXEs.
      4. Generates/reuses build\cert\ds_orca_test_root_sha1.{pfx,cer} and
         build\cert\ds_orca_test_root.{pfx,cer} without touching LocalMachine\Root.
      5. Stages the 12-file dist\ds-orca-mk3-driver\ layout (with x64\ and x86\ subfolders),
         dual-signs all 6 PEs (Pass 1 SHA-1, Pass 2 /as SHA-256), runs InfVerif & Inf2Cat
         (/os:Vista_X86,Vista_X64,7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64), dual-signs .cat, and verifies all
         dual signatures and exact 12 deliverables offline.
#>

[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$SdkVer = '10.0.26100.0'
$TestCertSubjectSha1 = 'CN=DS-ORCA MK3 Test Root (SHA-1)'
$TestCertSubjectSha256 = 'CN=DS-ORCA MK3 Test Root'
$TestPfxPassword = 'ds-orca-test'

function Resolve-ToolchainRoot {
    $candidates = @()
    if ($env:DSORCA_TOOLCHAIN) {
        $candidates += $env:DSORCA_TOOLCHAIN
    }
    $candidates += (Join-Path $RepoRoot '.tools\toolchain')
    $candidates += (Join-Path (Split-Path -Parent (Split-Path -Parent $RepoRoot)) '.tools\toolchain')

    foreach ($cand in $candidates) {
        if ($cand -and (Test-Path (Join-Path $cand 'kits\Include'))) {
            return (Resolve-Path $cand).Path
        }
    }
    throw "Could not locate .tools\toolchain directory."
}

function Invoke-CheckedCmd {
    param(
        [Parameter(Mandatory = $true)][string]$CommandLine,
        [Parameter(Mandatory = $true)][string]$Description
    )
    Write-Host "==> $Description" -ForegroundColor Cyan
    & cmd.exe /d /c $CommandLine
    if ($LASTEXITCODE -ne 0) {
        throw "$Description failed with exit code $LASTEXITCODE."
    }
}

function Invoke-CheckedExe {
    param(
        [Parameter(Mandatory = $true)][string]$ExePath,
        [Parameter(Mandatory = $false)][AllowEmptyCollection()][string[]]$Arguments = @(),
        [Parameter(Mandatory = $true)][string]$Description
    )
    Write-Host "==> $Description" -ForegroundColor Cyan
    & $ExePath @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Description failed with exit code $LASTEXITCODE."
    }
}

function Ensure-SingleTestCertificate {
    param(
        [Parameter(Mandatory = $true)][string]$CertDir,
        [Parameter(Mandatory = $true)][string]$BaseName,
        [Parameter(Mandatory = $true)][string]$Subject,
        [Parameter(Mandatory = $true)][string]$FriendlyName,
        [Parameter(Mandatory = $true)][ValidateSet('SHA1', 'SHA256')][string]$HashAlgorithm
    )

    $pfxPath = Join-Path $CertDir "$BaseName.pfx"
    $cerPath = Join-Path $CertDir "$BaseName.cer"

    if ((Test-Path $pfxPath) -and (Test-Path $cerPath)) {
        Write-Host "==> Reusing existing $HashAlgorithm project test certificate ($BaseName) in $CertDir" -ForegroundColor Cyan
        return @{
            PfxPath = $pfxPath
            CerPath = $cerPath
        }
    }

    Write-Host "==> Generating $HashAlgorithm project test certificate ($Subject)" -ForegroundColor Cyan
    $securePwd = ConvertTo-SecureString -String $TestPfxPassword -Force -AsPlainText
    $cert = $null
    try {
        $cert = New-SelfSignedCertificate `
            -Type CodeSigningCert `
            -HashAlgorithm $HashAlgorithm `
            -Subject $Subject `
            -FriendlyName $FriendlyName `
            -CertStoreLocation 'Cert:\CurrentUser\My' `
            -KeyExportPolicy Exportable `
            -KeyLength 2048 `
            -NotAfter (Get-Date).AddYears(10)

        Export-PfxCertificate -Cert $cert -FilePath $pfxPath -Password $securePwd | Out-Null
        Export-Certificate -Cert $cert -FilePath $cerPath -Type CERT | Out-Null
    }
    finally {
        if ($cert -and $cert.Thumbprint) {
            $storePath = "Cert:\CurrentUser\My\$($cert.Thumbprint)"
            if (Test-Path $storePath) {
                Remove-Item -LiteralPath $storePath -DeleteKey -Force -ErrorAction SilentlyContinue
            }
        }
    }

    return @{
        PfxPath = $pfxPath
        CerPath = $cerPath
    }
}

function Ensure-TestCertificates {
    param(
        [Parameter(Mandatory = $true)][string]$CertDir
    )
    if (-not (Test-Path $CertDir)) {
        New-Item -ItemType Directory -Path $CertDir -Force | Out-Null
    }

    $sha1 = Ensure-SingleTestCertificate `
        -CertDir $CertDir `
        -BaseName 'ds_orca_test_root_sha1' `
        -Subject $TestCertSubjectSha1 `
        -FriendlyName 'DS-ORCA MK3 Test Root (SHA-1)' `
        -HashAlgorithm 'SHA1'

    $sha256 = Ensure-SingleTestCertificate `
        -CertDir $CertDir `
        -BaseName 'ds_orca_test_root' `
        -Subject $TestCertSubjectSha256 `
        -FriendlyName 'DS-ORCA MK3 Test Root' `
        -HashAlgorithm 'SHA256'

    return @{
        Sha1PfxPath   = $sha1.PfxPath
        Sha1CerPath   = $sha1.CerPath
        Sha256PfxPath = $sha256.PfxPath
        Sha256CerPath = $sha256.CerPath
    }
}

function Invoke-DualSign {
    param(
        [Parameter(Mandatory = $true)][string]$SignToolPath,
        [Parameter(Mandatory = $true)][string]$Sha1PfxPath,
        [Parameter(Mandatory = $true)][string]$Sha256PfxPath,
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][string]$Label
    )
    Invoke-CheckedExe -ExePath $SignToolPath -Arguments @(
        'sign', '/fd', 'SHA1', '/f', $Sha1PfxPath, '/p', $TestPfxPassword, $FilePath
    ) -Description "SHA-1 primary test-sign $Label"

    Invoke-CheckedExe -ExePath $SignToolPath -Arguments @(
        'sign', '/as', '/fd', 'SHA256', '/f', $Sha256PfxPath, '/p', $TestPfxPassword, $FilePath
    ) -Description "SHA-256 append test-sign $Label"
}

function Invoke-SignToolVerifyRaw {
    param(
        [Parameter(Mandatory = $true)][string]$SignToolPath,
        [Parameter(Mandatory = $true)][string[]]$Arguments
    )
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & $SignToolPath @Arguments 2>&1
        $code = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $prevPref
    }
    return @{
        ExitCode = $code
        Text     = (($out | ForEach-Object { $_.ToString() }) -join "`n")
    }
}

function Verify-OfflineDualSignature {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][string]$SignToolPath,
        [Parameter(Mandatory = $true)][System.Security.Cryptography.X509Certificates.X509Certificate2]$Sha1Root,
        [Parameter(Mandatory = $true)][System.Security.Cryptography.X509Certificates.X509Certificate2]$Sha256Root,
        [Parameter(Mandatory = $false)][string]$CatalogPath = ''
    )
    if (-not (Test-Path $FilePath)) {
        throw "Signed artifact missing: $FilePath"
    }

    $isCatalogFile = ([System.IO.Path]::GetExtension($FilePath) -ieq '.cat')
    $verifyArgs = if ($CatalogPath) {
        @('verify', '/pa', '/all', '/v', '/c', $CatalogPath, $FilePath)
    } elseif ($isCatalogFile) {
        @('verify', '/pa', '/v', '/ds', '0', $FilePath)
    } else {
        @('verify', '/pa', '/all', '/v', $FilePath)
    }

    $res = Invoke-SignToolVerifyRaw -SignToolPath $SignToolPath -Arguments $verifyArgs
    $hasHashError = ($res.Text -match 'did not verify' -or $res.Text -match 'corrupt' -or $res.Text -match 'No signature found')
    if ($hasHashError) {
        throw "signtool verify reported signature/hash error for $FilePath (exit=$($res.ExitCode)):`n$($res.Text)"
    }

    $untrustedOnly = ($res.Text -match 'not trusted by the trust provider' -or $res.Text -match '0x800B0109')
    if ($res.ExitCode -ne 0 -and -not $untrustedOnly) {
        throw "signtool verify failed unexpectedly for $FilePath (exit=$($res.ExitCode)):`n$($res.Text)"
    }

    if ($CatalogPath) {
        if ($res.Text -notmatch 'File is signed in catalog') {
            throw "Catalog verification did not report 'File is signed in catalog' for ${FilePath}:`n$($res.Text)"
        }
        $matchesAnyRoot = ($res.Text -match $Sha1Root.Thumbprint) -or ($res.Text -match $Sha256Root.Thumbprint)
        if (-not $matchesAnyRoot) {
            throw "Catalog verification output for $FilePath did not reference expected root thumbprints:`n$($res.Text)"
        }
        Write-Host "    [PASS] $FilePath : catalog-verified ($((Split-Path -Leaf $CatalogPath)))" -ForegroundColor Green
        return
    }

    if ($isCatalogFile) {
        # Verify Primary Signature Index 0 (SHA-1) from signtool /ds 0 output
        if ($res.Text -notmatch 'Hash of file \(sha1\)' -or $res.Text -notmatch $Sha1Root.Thumbprint) {
            throw "Catalog Primary Signature Index 0 on $FilePath is not valid SHA-1 chaining to $($Sha1Root.Thumbprint):`n$($res.Text)"
        }

        # Cryptographically verify nested SHA-256 signature (szOID_NESTED_SIGNATURE 1.3.6.1.4.1.311.2.4.1) via SignedCms
        Add-Type -AssemblyName System.Security -ErrorAction SilentlyContinue
        $cms = New-Object System.Security.Cryptography.Pkcs.SignedCms
        $cms.Decode([System.IO.File]::ReadAllBytes($FilePath))
        $cms.CheckSignature($true)
        if ($cms.SignerInfos.Count -lt 1) {
            throw "Outer SignedCms in $FilePath has no SignerInfos."
        }
        $outerSigner = $cms.SignerInfos[0]
        if ($outerSigner.Certificate.Thumbprint -ne $Sha1Root.Thumbprint) {
            throw "Outer catalog signature thumbprint $($outerSigner.Certificate.Thumbprint) does not match expected SHA-1 root $($Sha1Root.Thumbprint)."
        }
        if ($outerSigner.DigestAlgorithm.FriendlyName -notmatch 'sha1') {
            throw "Outer catalog signature digest algorithm '$($outerSigner.DigestAlgorithm.FriendlyName)' is not SHA-1."
        }

        $nestedAttr = $null
        foreach ($attr in $outerSigner.UnsignedAttributes) {
            if ($attr.Oid.Value -eq '1.3.6.1.4.1.311.2.4.1') {
                $nestedAttr = $attr
                break
            }
        }
        if (-not $nestedAttr -or $nestedAttr.Values.Count -lt 1) {
            throw "Missing nested SHA-256 signature attribute (1.3.6.1.4.1.311.2.4.1) in catalog $FilePath."
        }

        $nestedCms = New-Object System.Security.Cryptography.Pkcs.SignedCms($cms.ContentInfo, $true)
        $nestedCms.Decode($nestedAttr.Values[0].RawData)
        $nestedCms.CheckSignature($true)
        if ($nestedCms.SignerInfos.Count -lt 1) {
            throw "Nested SignedCms in $FilePath has no SignerInfos."
        }
        $nestedSigner = $nestedCms.SignerInfos[0]
        if ($nestedSigner.Certificate.Thumbprint -ne $Sha256Root.Thumbprint) {
            throw "Nested catalog signature thumbprint $($nestedSigner.Certificate.Thumbprint) does not match expected SHA-256 root $($Sha256Root.Thumbprint)."
        }
        if ($nestedSigner.DigestAlgorithm.FriendlyName -notmatch 'sha256') {
            throw "Nested catalog signature digest algorithm '$($nestedSigner.DigestAlgorithm.FriendlyName)' is not SHA-256."
        }

        $statusNote = if ($res.ExitCode -eq 0) { 'trusted' } else { 'roots not installed on clean host' }
        Write-Host "    [PASS] $FilePath : dual-signed SHA-1 ($($Sha1Root.Thumbprint)) + nested SHA-256 ($($Sha256Root.Thumbprint)) [$statusNote]" -ForegroundColor Green
        return
    }

    # Verify both Signature Index: 0 (SHA-1) and Signature Index: 1 (SHA-256)
    $sig0Match = [regex]::Match($res.Text, '(?s)Signature Index:\s*0\b.*?(?=Signature Index:\s*1\b|\z)')
    $sig1Match = [regex]::Match($res.Text, '(?s)Signature Index:\s*1\b.*')
    if (-not $sig0Match.Success) {
        throw "Missing 'Signature Index: 0' in signtool verify output for ${FilePath}:`n$($res.Text)"
    }
    if (-not $sig1Match.Success) {
        throw "Missing 'Signature Index: 1' in signtool verify output for ${FilePath}:`n$($res.Text)"
    }

    $sig0Text = $sig0Match.Value
    $sig1Text = $sig1Match.Value
    if ($sig0Text -notmatch 'Hash of file \(sha1\)' -or $sig0Text -notmatch $Sha1Root.Thumbprint) {
        throw "Signature Index 0 on $FilePath is not valid SHA-1 chaining to $($Sha1Root.Thumbprint):`n$sig0Text"
    }
    if ($sig1Text -notmatch 'Hash of file \(sha256\)' -or $sig1Text -notmatch $Sha256Root.Thumbprint) {
        throw "Signature Index 1 on $FilePath is not valid SHA-256 chaining to $($Sha256Root.Thumbprint):`n$sig1Text"
    }

    $statusNote = if ($res.ExitCode -eq 0) { 'trusted' } else { 'roots not installed on clean host' }
    Write-Host "    [PASS] $FilePath : dual-signed SHA-1 ($($Sha1Root.Thumbprint)) + SHA-256 ($($Sha256Root.Thumbprint)) [$statusNote]" -ForegroundColor Green
}

Push-Location $RepoRoot
try {
    $ToolchainRoot = Resolve-ToolchainRoot
    $KitsRoot = Join-Path $ToolchainRoot 'kits'
    $SignTool = Join-Path $KitsRoot "bin\$SdkVer\x64\signtool.exe"
    $Inf2Cat = Join-Path $KitsRoot "bin\$SdkVer\x86\Inf2Cat.exe"
    $InfVerif = Join-Path $KitsRoot "tools\$SdkVer\x64\infverif.exe"

    if (-not (Test-Path $SignTool)) { throw "signtool.exe not found at $SignTool" }
    if (-not (Test-Path $Inf2Cat)) { throw "Inf2Cat.exe not found at $Inf2Cat" }

    # 1. Build dual-arch kernel drivers, ASIO DLLs + test hosts, tray control panels, and VM verification tools
    Invoke-CheckedCmd -CommandLine "`"$RepoRoot\driver\build_driver.cmd`"" -Description 'Build dual-arch ds_orca_uac2.sys (x64 & x86 WDM)'
    Invoke-CheckedCmd -CommandLine "`"$RepoRoot\asio\build_asio.cmd`"" -Description 'Build dual-arch ASIO DLLs and asio_host_test'
    Invoke-CheckedCmd -CommandLine "`"$RepoRoot\panel\build_panel.cmd`"" -Description 'Build dual-arch ds_orca_panel.exe (x64 & x86)'
    Invoke-CheckedCmd -CommandLine "`"$RepoRoot\tests\build_vm_tools.cmd`"" -Description 'Build dual-arch wasapi_player64.exe & wasapi_player32.exe'

    # 2. Build and run C11 core unit tests (x64 and x86)
    foreach ($arch in @('x64', 'x86')) {
        $suffix = if ($arch -eq 'x64') { '64' } else { '32' }
        $objDir = Join-Path $RepoRoot "build\$arch"
        if (-not (Test-Path $objDir)) { New-Item -ItemType Directory -Path $objDir -Force | Out-Null }
        $coreExe = Join-Path $RepoRoot "build\test_core$suffix.exe"
        $compileCmd = "`"$RepoRoot\scripts\toolchain_env.cmd`" $arch cl /nologo /TC /std:c11 /W4 /WX /O2 /I`"$RepoRoot`" /Fo`"$objDir\\`" /Fe:`"$coreExe`" `"$RepoRoot\core\uac2_desc.c`" `"$RepoRoot\core\cadence.c`" `"$RepoRoot\core\pcm24.c`" `"$RepoRoot\core\mixer_src.c`" `"$RepoRoot\tests\test_core.c`""
        Invoke-CheckedCmd -CommandLine $compileCmd -Description "Build test_core$suffix.exe ($arch)"
        Invoke-CheckedExe -ExePath $coreExe -Arguments @() -Description "Run test_core$suffix.exe"
    }

    # 3. Run ASIO unit compliance tests, WASAPI player self-tests, and control panel self-tests (x64 & x86)
    $sysPath64 = Join-Path $RepoRoot 'build\x64\Release\ds_orca_uac2.sys'
    $sysPath32 = Join-Path $RepoRoot 'build\Win32\Release\ds_orca_uac2.sys'
    $asioDll64 = Join-Path $RepoRoot 'build\x64\Release\ds_orca_asio64.dll'
    $asioDll32 = Join-Path $RepoRoot 'build\Win32\Release\ds_orca_asio32.dll'
    $panelExe64 = Join-Path $RepoRoot 'build\x64\Release\ds_orca_panel.exe'
    $panelExe32 = Join-Path $RepoRoot 'build\Win32\Release\ds_orca_panel.exe'

    Invoke-CheckedExe -ExePath (Join-Path $RepoRoot 'build\asio_host_test64.exe') -Arguments @('--unit', '--dll', $asioDll64) -Description 'Run asio_host_test64 --unit'
    Invoke-CheckedExe -ExePath (Join-Path $RepoRoot 'build\asio_host_test32.exe') -Arguments @('--unit', '--dll', $asioDll32) -Description 'Run asio_host_test32 --unit'
    Invoke-CheckedExe -ExePath (Join-Path $RepoRoot 'build\wasapi_player64.exe') -Arguments @('--self-test') -Description 'Run wasapi_player64 --self-test'
    Invoke-CheckedExe -ExePath (Join-Path $RepoRoot 'build\wasapi_player32.exe') -Arguments @('--self-test') -Description 'Run wasapi_player32 --self-test'
    Invoke-CheckedExe -ExePath $panelExe64 -Arguments @('--self-test') -Description 'Run x64 ds_orca_panel --self-test'
    Invoke-CheckedExe -ExePath $panelExe32 -Arguments @('--self-test') -Description 'Run x86 ds_orca_panel --self-test'

    # 4. Static Windows Vista+ (6.0) PE import & subsystem audit (kernel + usermode)
    $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
    if (-not $pythonCmd) { throw "python executable not found on PATH." }
    $auditScript = Join-Path $RepoRoot 'tools\check_win81_imports.py'

    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--self-test') -Description 'Run check_win81_imports.py --self-test'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--verbose', $sysPath64) -Description 'Static Vista+ x64 kernel PE import audit (ds_orca_uac2.sys)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--verbose', $sysPath32) -Description 'Static Vista+ x86 kernel PE import audit (ds_orca_uac2.sys)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', $asioDll64) -Description 'Static Vista+ usermode PE audit (ds_orca_asio64.dll)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', $asioDll32) -Description 'Static Vista+ usermode PE audit (ds_orca_asio32.dll)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', $panelExe64) -Description 'Static Vista+ usermode PE audit (x64 ds_orca_panel.exe)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', $panelExe32) -Description 'Static Vista+ usermode PE audit (x86 ds_orca_panel.exe)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', (Join-Path $RepoRoot 'build\wasapi_player64.exe')) -Description 'Static Vista+ usermode PE audit (wasapi_player64.exe)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', (Join-Path $RepoRoot 'build\wasapi_player32.exe')) -Description 'Static Vista+ usermode PE audit (wasapi_player32.exe)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', (Join-Path $RepoRoot 'build\asio_host_test64.exe')) -Description 'Static Vista+ usermode PE audit (asio_host_test64.exe)'
    Invoke-CheckedExe -ExePath $pythonCmd.Source -Arguments @($auditScript, '--usermode', (Join-Path $RepoRoot 'build\asio_host_test32.exe')) -Description 'Static Vista+ usermode PE audit (asio_host_test32.exe)'

    # 5. Ensure dual project test signing certificates in build\cert (clean host stores untouched)
    $certFiles = Ensure-TestCertificates -CertDir (Join-Path $RepoRoot 'build\cert')

    # 6. Stage 12-file offline distribution directory (with x64\ and x86\ subfolders)
    $distDir = Join-Path $RepoRoot 'dist\ds-orca-mk3-driver'
    if (Test-Path $distDir) {
        Remove-Item -Path $distDir -Recurse -Force
    }
    $distX64Dir = Join-Path $distDir 'x64'
    $distX86Dir = Join-Path $distDir 'x86'
    New-Item -ItemType Directory -Path $distX64Dir -Force | Out-Null
    New-Item -ItemType Directory -Path $distX86Dir -Force | Out-Null

    $copyPairs = @(
        @((Join-Path $RepoRoot 'pkg\ds_orca_uac2.inf'), (Join-Path $distDir 'ds_orca_uac2.inf')),
        @($asioDll64,                                  (Join-Path $distDir 'ds_orca_asio64.dll')),
        @($asioDll32,                                  (Join-Path $distDir 'ds_orca_asio32.dll')),
        @($certFiles.Sha256CerPath,                    (Join-Path $distDir 'ds_orca_test_root.cer')),
        @($certFiles.Sha1CerPath,                      (Join-Path $distDir 'ds_orca_test_root_sha1.cer')),
        @((Join-Path $RepoRoot 'pkg\install.bat'),     (Join-Path $distDir 'install.bat')),
        @((Join-Path $RepoRoot 'pkg\uninstall.bat'),   (Join-Path $distDir 'uninstall.bat')),
        @($sysPath64,                                  (Join-Path $distX64Dir 'ds_orca_uac2.sys')),
        @($panelExe64,                                 (Join-Path $distX64Dir 'ds_orca_panel.exe')),
        @($sysPath32,                                  (Join-Path $distX86Dir 'ds_orca_uac2.sys')),
        @($panelExe32,                                 (Join-Path $distX86Dir 'ds_orca_panel.exe'))
    )
    foreach ($pair in $copyPairs) {
        Copy-Item -Path $pair[0] -Destination $pair[1] -Force
    }

    $distInf = Join-Path $distDir 'ds_orca_uac2.inf'
    $distCat = Join-Path $distDir 'ds_orca_uac2.cat'
    $distAsio64 = Join-Path $distDir 'ds_orca_asio64.dll'
    $distAsio32 = Join-Path $distDir 'ds_orca_asio32.dll'
    $distSys64 = Join-Path $distX64Dir 'ds_orca_uac2.sys'
    $distPanel64 = Join-Path $distX64Dir 'ds_orca_panel.exe'
    $distSys32 = Join-Path $distX86Dir 'ds_orca_uac2.sys'
    $distPanel32 = Join-Path $distX86Dir 'ds_orca_panel.exe'

    # 7. Dual-sign all 6 staged PE files BEFORE Inf2Cat so catalog hashes match signed PEs (offline, no /tr)
    $peArtifacts = @(
        @{ Path = $distSys64;   Label = 'x64\ds_orca_uac2.sys' },
        @{ Path = $distSys32;   Label = 'x86\ds_orca_uac2.sys' },
        @{ Path = $distAsio64;  Label = 'ds_orca_asio64.dll' },
        @{ Path = $distAsio32;  Label = 'ds_orca_asio32.dll' },
        @{ Path = $distPanel64; Label = 'x64\ds_orca_panel.exe' },
        @{ Path = $distPanel32; Label = 'x86\ds_orca_panel.exe' }
    )
    foreach ($pe in $peArtifacts) {
        Invoke-DualSign -SignToolPath $SignTool -Sha1PfxPath $certFiles.Sha1PfxPath -Sha256PfxPath $certFiles.Sha256PfxPath -FilePath $pe.Path -Label $pe.Label
    }

    # 8. Validate INF via InfVerif if available
    if (Test-Path $InfVerif) {
        Invoke-CheckedExe -ExePath $InfVerif -Arguments @('/v', $distInf) -Description 'Run InfVerif on ds_orca_uac2.inf'
    } else {
        Write-Host "==> InfVerif.exe not found; skipping InfVerif" -ForegroundColor Yellow
    }

    # 9. Generate cross-OS catalog for Windows Vista, 7, 8.1, and 10/11 (x86 & x64)
    $osTarget = 'Vista_X86,Vista_X64,7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64'
    Invoke-CheckedExe -ExePath $Inf2Cat -Arguments @("/driver:$distDir", "/os:$osTarget") -Description "Generate catalog via Inf2Cat (/os:$osTarget)"
    if (-not (Test-Path $distCat)) {
        throw "Inf2Cat did not produce expected catalog: $distCat"
    }

    # 10. Dual-sign catalog offline (SHA-1 primary + SHA-256 append, no /tr)
    Invoke-DualSign -SignToolPath $SignTool -Sha1PfxPath $certFiles.Sha1PfxPath -Sha256PfxPath $certFiles.Sha256PfxPath -FilePath $distCat -Label 'ds_orca_uac2.cat'

    # 11. Verify dual signatures against ds_orca_test_root_sha1.cer and ds_orca_test_root.cer without polluting LocalMachine stores
    Write-Host "==> Verifying dual SHA-1 + SHA-256 Authenticode signatures offline" -ForegroundColor Cyan
    $sha1RootObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($certFiles.Sha1CerPath)
    $sha256RootObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($certFiles.Sha256CerPath)

    foreach ($signedArtifact in @($distSys64, $distSys32, $distAsio64, $distAsio32, $distPanel64, $distPanel32, $distCat)) {
        Verify-OfflineDualSignature -FilePath $signedArtifact -SignToolPath $SignTool -Sha1Root $sha1RootObj -Sha256Root $sha256RootObj
    }
    foreach ($catMember in @($distInf, $distSys64, $distSys32)) {
        Verify-OfflineDualSignature -FilePath $catMember -SignToolPath $SignTool -Sha1Root $sha1RootObj -Sha256Root $sha256RootObj -CatalogPath $distCat
    }

    # 12. Verify exact 12 deliverables in dist\ds-orca-mk3-driver
    $expectedFiles = @(
        'ds_orca_uac2.inf',
        'ds_orca_uac2.cat',
        'ds_orca_asio64.dll',
        'ds_orca_asio32.dll',
        'ds_orca_test_root.cer',
        'ds_orca_test_root_sha1.cer',
        'install.bat',
        'uninstall.bat',
        'x64\ds_orca_uac2.sys',
        'x64\ds_orca_panel.exe',
        'x86\ds_orca_uac2.sys',
        'x86\ds_orca_panel.exe'
    )
    $actualFiles = @(Get-ChildItem -Path $distDir -File -Recurse | ForEach-Object {
        $_.FullName.Substring($distDir.Length + 1)
    })
    foreach ($req in $expectedFiles) {
        if ($actualFiles -notcontains $req) {
            throw "Missing expected deliverable in ${distDir}: $req"
        }
    }
    if ($actualFiles.Count -ne $expectedFiles.Count) {
        throw "Unexpected extra files in ${distDir}: $($actualFiles -join ', ')"
    }

    Write-Host ""
    Write-Host "=== BUILD & PACKAGING SUCCEEDED ===" -ForegroundColor Green
    Write-Host "Bundle path: $distDir"
    Write-Host "SHA-1 Root:  $($sha1RootObj.Subject) ($($sha1RootObj.Thumbprint))"
    Write-Host "SHA-256 Root:$($sha256RootObj.Subject) ($($sha256RootObj.Thumbprint))"
    Write-Host "Deliverables ($($actualFiles.Count)):"
    foreach ($f in ($actualFiles | Sort-Object)) {
        $len = (Get-Item (Join-Path $distDir $f)).Length
        Write-Host ("  - {0,-28} {1,10} bytes" -f $f, $len)
    }
}
finally {
    Get-ChildItem -Path 'Cert:\CurrentUser\My' -ErrorAction SilentlyContinue |
        Where-Object { $_.Subject -like '*DS-ORCA*' } |
        ForEach-Object {
            Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($_.Thumbprint)" -DeleteKey -Force -ErrorAction SilentlyContinue
        }
    Pop-Location
}
