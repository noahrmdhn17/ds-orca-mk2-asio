# DS-ORCA MK3 Windows 7 (RTM / SP1) + 32-Bit x86 & 64-Bit x64 Support (`v1.2.5.0` Beta) — Design

**Date:** 2026-12-02  
**Branch:** `win7-support`  
**Size:** Project  
**Status:** Approved

---

## 1. Intent & Why

Extend the DS-ORCA MK3 driver stack backward to **Windows 7 (including unpatched Windows 7 RTM Build 7600, no SP1 or SHA-2 updates required)** and across **both 64-bit (x64) and 32-bit (x86) Windows**, packaged as beta **`1.2.5.0`** (with `1.3.0` held for public release after beta validation). Runtime audio, WaveRT, ASIO, mixer/SRC, Safe Mode, and control panel behavior on Windows 8.1 / 10 / 11 x64 must remain identical to `v1.2.0`.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- Ship a **single unified offline bundle** (`dist\ds-orca-mk3-driver\`) that installs and runs cleanly on **Windows 7 RTM / SP1, Windows 8.1, Windows 10, and Windows 11**, on both **x64** and **x86**.
- Build native x64 and x86 binaries for `ds_orca_uac2.sys` and `ds_orca_panel.exe`, alongside the existing dual-arch `ds_orca_asio64.dll` and `ds_orca_asio32.dll`.
- Version this beta as **`1.2.5.0`** (`DriverVer = 12/02/2026,1.2.5.0`, `DSORCA_DRIVER_VERSION_PACKED = 0x00010205u`, panel About tab `Version 1.2.5.0 (Beta)`) so it upgrades cleanly over `1.2.0.0` via `pnputil` and leaves `1.3.0.0` open for the final public release.
- Keep **NX non-paged pool** and **NX MDL mapping** active at runtime on Windows 8.1 / 10 / 11 via `POOL_NX_OPTIN=1` + `ExInitializeDriverRuntime(DrvRtPoolNxOptIn)`, while falling back safely on Windows 7 RTM/SP1.
- Integrate official **Microsoft WDK `10.0.22621.0` (Windows 11 22H2)** `km\x86` libraries & headers cleanly into `.tools\toolchain\kits\` without modifying the host OS.
- Enforce the Windows 7 (`6.1`) binary/import ceiling for **both** x64 (`PE32+`) and x86 (`PE32`) kernel drivers and all user-mode binaries automatically in `scripts\build_dist.ps1`.

### Non-Goals
- Windows XP / Vista or ARM64 support.
- Changing any USB protocol, UAC 2.0 descriptor parsing, isochronous URB cadence/ring depth, WaveRT/ASIO mixer/SRC DSP, or shared IOCTL ABI (`shared/dsorca_ioctl.h` layout stays byte-for-byte identical).
- Bumping to `1.3.0` or updating public release docs (`README.md`, `AGENTS.md`) during this beta pass.

### Anti-Goals
- Regressing NX pool/MDL security protections or breaking Authenticode/catalog validation on Windows 8.1, 10, or 11 x64.
- Breaking 32-bit WOW64 DAW ASIO support on 64-bit Windows (`ds_orca_asio32.dll` in `SysWOW64` must still be installed alongside `ds_orca_asio64.dll` in `System32` on x64 hosts).
- Polluting the build host's system WDK installation or `LocalMachine\Root` certificate store.
- Shipping any binary with PE subsystem `> 6.1`, hardcoded `NonPagedPoolNx` / `MdlMappingNoExecute`, or `BufferOverflowFastFailK.lib` (`int 0x29`).

---

## 3. Constraints & Verified Findings

1. **WDK `10.0.26100.0` dropped `km\x86`:** Verified directly on `.tools\toolchain` and NuGet (`Microsoft.Windows.WDK.x86 10.0.26100.6584` contains `0` files under `km/x86/`). Official **WDK `10.0.22621.0` (22H2, Build 22621.5193)** is the last Microsoft WDK shipping `km\x86` kernel libraries (`ntoskrnl.lib`, `hal.lib`, `portcls.lib`, `usbd.lib`, `BufferOverflowK.lib`, and x86 64-bit integer runtime helpers).
2. **All 61 existing kernel imports & all user-mode imports exist on Windows 7 RTM (Build 7600):** Verified against the built `ds_orca_uac2.sys`, `ds_orca_asio64.dll`, `ds_orca_asio32.dll`, and `ds_orca_panel.exe`. Static `/MT` linking removes any SP1 / KB2999226 Universal CRT dependency on unpatched Win7 RTM.
3. **Unpatched Windows 7 RTM signing requirements:** Empirically verified with the local WDK `10.0.26100.0` toolchain:
   - `Inf2Cat.exe` accepts `/os:7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64` and generates a v1 catalog (SHA-1 member hashes).
   - `signtool.exe` succeeds with two-pass dual-signing (`/fd SHA1` primary + `/as /fd SHA256` append) on both PE files and `.cat` files.
   - Because unpatched Win7 RTM `ci.dll` rejects SHA-256 certificates as well as SHA-256 digests, the SHA-1 primary pass requires a **SHA-1 test root certificate**, while the appended SHA-256 pass uses the existing **SHA-256 test root certificate**.
4. **Hard Architecture Invariants:** Preserve pure WDM + PortCls WaveRT (zero KMDF), pure C11 integer-only `core/`, WOW64-safe `shared/dsorca_ioctl.h` (all `dsorca_chk_*_size` static assertions passing on both x64 and x86), non-exclusive `\ctrl` vs. exclusive `\asio` ownership, and PnP removal/surprise-removal safety.

---

## 4. Approaches Considered

### Approach 1 (Selected): Single Unified Multi-Arch Bundle (x64 + x86, Win7 RTM–Win11) with Dual-Cert Dual-Signing
- One build pipeline (`scripts\build_dist.ps1`) producing one `dist\ds-orca-mk3-driver\` package covering Windows 7 RTM/SP1, 8.1, 10, and 11 on both x64 and x86.
- `scripts/toolchain_env.cmd` uses WDK `10.0.26100.0` for `km_x64`, user-mode (`x64`/`x86`), and packaging tools (`signtool`, `Inf2Cat`, `InfVerif`), and adds WDK `10.0.22621.0` (`km\x86`) specifically for `km_x86`.
- Single multi-arch INF (`NTx86,NTamd64`) referencing `x86\ds_orca_uac2.sys` and `x64\ds_orca_uac2.sys`, single cross-OS catalog (`/os:7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64`), and dual-cert dual-signing (SHA-1 root primary + SHA-256 root appended).
- Native x64 and x86 panel binaries (`x64\ds_orca_panel.exe`, `x86\ds_orca_panel.exe`) installed according to OS architecture by `install.bat`.
- **Why selected:** One download for every user, zero driver source divergence between architectures or Windows versions, and identical runtime NX behavior on Windows 8.1+.
- **Trade-offs:** Bundle grows from 9 flat files to 12 files (with `x64\` and `x86\` subfolders and `ds_orca_test_root_sha1.cer`), requires extracting WDK `10.0.22621.0` `km\x86` into `.tools\toolchain\kits\`, and uses a v1 (SHA-1 member hash) catalog dual-signed with SHA-1 + SHA-256.

### Approach 2 (Rejected): Separate Release Bundles (x64 vs. x86 and/or Win7 vs. Win8.1+)
- Keeps the existing 9-file SHA-256 v2 bundle untouched for Win8.1+ x64 and produces separate legacy/x86 bundles.
- **Why rejected:** Doubles/triples distribution artifacts, complicates installer/tester documentation, and offers no runtime advantage because the driver code itself is shared cleanly via runtime NX opt-in.

---

## 5. Detailed Technical Design

### 5.1 Toolchain Acquisition & Environment (`.tools\fetch_toolchain.py`, `scripts/toolchain_env.cmd`)
- **WDK `10.0.22621.0` `km\x86` layout:**
  - Acquire Microsoft's official WDK `10.0.22621` (22H2, `https://go.microsoft.com/fwlink/?linkid=2330411`) offline via `wdksetup.exe /layout` into `.tools\downloads\wdk_22621_layout\` (or extract only the x86 KM headers & libraries MSIs using `msiexec /a` into a staging dir) and copy `Include\10.0.22621.0\km\`, `Include\10.0.22621.0\shared\`, and `Lib\10.0.22621.0\km\x86\` into `.tools\toolchain\kits\`.
  - Do **not** install WDK 22621 globally on the host OS.
  - Update `.tools\fetch_toolchain.py` so the x86 WDK 22621 extraction step is documented and reproducible.
- **`scripts/toolchain_env.cmd`:**
  - Add modes `km_x64` (keep `km` as an alias for `km_x64`) and `km_x86`:
    - `km` / `km_x64`: `SDK_VER=10.0.26100.0`, `Hostx64\x64`, `Include\10.0.26100.0\km`, `Lib\10.0.26100.0\km\x64`.
    - `km_x86`: `WDK_X86_VER=10.0.22621.0`, `Hostx64\x86`, `Include\10.0.22621.0\km`, `Include\10.0.22621.0\shared`, `Lib\10.0.22621.0\km\x86`.
  - Keep `x64` and `x86` user-mode modes on `10.0.26100.0` (which already includes both `um\x64`, `um\x86`, `ucrt\x64`, and `ucrt\x86`).

### 5.2 Beta Versioning (`1.2.5.0`)
Update all version sites consistently to beta `1.2.5.0` (holding `1.3.0` for public release):
- `pkg/ds_orca_uac2.inf`: `DriverVer = 12/02/2026,1.2.5.0`
- `shared/dsorca_ioctl.h`: `#define DSORCA_DRIVER_VERSION_PACKED 0x00010205u /* 1.2.5 */`
- `tests/test_core.c`: update `TEST_ASSERT(DSORCA_DRIVER_VERSION_PACKED == 0x00010205u)`
- `panel/panel_ui.cpp`: `DS-ORCA MK3 USB Audio Driver — Version 1.2.5.0 (Beta)` and build line showing `Release Build — Windows 7 / 8.1 / 10 / 11 (x64)` on 64-bit builds and `Release Build — Windows 7 / 8.1 / 10 / 11 (x86)` on 32-bit builds.

### 5.3 Kernel Driver (`driver/`) — Windows 7 + Dual-Arch x64 & x86
1. **Runtime NX Pool Opt-In (fixes Win7 `BAD_POOL_CALLER`):**
   - Retain `/DPOOL_NX_OPTIN=1` and `ExInitializeDriverRuntime(DrvRtPoolNxOptIn)` in `driver/adapter.cpp:833`.
   - Replace all 8 hardcoded `NonPagedPoolNx` occurrences with `NonPagedPool` (expands to `ExDefaultNonPagedPoolType` → `NonPagedPoolExecute` on Win7, `NonPagedPoolNx` on Win8+):
     - `driver/driver.h:26` (`DsOrcaAllocNonPaged`)
     - `driver/adapter.cpp:27` (`operator new`: pass `poolType` directly instead of overriding to `NonPagedPoolNx`), lines `645`, `658`, `817`
     - `driver/topology.cpp:941`
     - `driver/wavert.cpp:1910`, `1975`
2. **Runtime NX MDL Opt-In (fixes Win7 `MdlMappingNoExecute`):**
   - In `driver/asio_iface.cpp:90`, replace `NormalPagePriority | MdlMappingNoExecute` with `NormalPagePriority | ExDefaultMdlProtection` (`0` on Win7, `MdlMappingNoExecute` on Win8+).
3. **Stack-Cookie Runtime Library (fixes Win7 missing `__fastfail`):**
   - Replace `BufferOverflowFastFailK.lib` with `BufferOverflowK.lib` for both x64 and x86 in `driver/build_driver.cmd` and `driver/ds_orca_uac2.vcxproj`.
4. **32-Bit x86 Kernel Portability Fixes:**
   - **`IoIs32bitProcess` guard (`driver/asio_iface.cpp:353,403,688`):** Add a static inline helper `DsOrcaIs32BitClient(_In_opt_ PIRP Irp)` that returns `IoIs32bitProcess(Irp)` under `#ifdef _WIN64` and unconditionally returns `TRUE` under `#else` (x86 `ntoskrnl.exe` does not export `IoIs32bitProcess`; every user client on x86 Windows is 32-bit).
   - **File-object magic constants (`driver/driver.h:229-230`):** Guard by `#ifdef _WIN64` (`0x4153494F4D4B3301ULL` / `0x4354524C4D4B3302ULL`) vs. `#else` (`0x4D4B3301u` / `0x4D4B3302u`) so `(PVOID)(ULONG_PTR)` casts emit zero truncation warnings under `/W4 /WX`.
   - **x86 Calling Convention (`/Gz`):** Compile all x86 kernel C and C++ translation units (`core/*.c`, `driver/*.c`, `driver/*.cpp`) with `/Gz` (`__stdcall` default, matching WDK x86 conventions); `operator new` and `operator delete` remain explicitly `__cdecl`, and `STDMETHODIMP_` / WDM / PortCls callbacks match `__stdcall`.
   - **x86 64-bit Integer Helpers:** Link `int64.lib` / `libcntpr.lib` (as provided by WDK `10.0.22621.0\km\x86`) if needed for `_aulldiv` / `_aullrem` / `_allmul` generated from `ULONGLONG` arithmetic in `wavert.cpp` and `core/`, verifying zero disallowed DLL imports.
   - **x86 Entry Point & Linker Flags:**
     - `x64`: `/D_AMD64_ /DNTDDI_VERSION=0x06010000 /D_WIN32_WINNT=0x0601 /DPOOL_NX_OPTIN=1`, link `/MACHINE:X64 /DRIVER /SUBSYSTEM:NATIVE,6.01 /INTEGRITYCHECK /ENTRY:GsDriverEntry ...` → `build\x64\Release\ds_orca_uac2.sys`.
     - `x86`: `/D_X86_ /Gz /DNTDDI_VERSION=0x06010000 /D_WIN32_WINNT=0x0601 /DPOOL_NX_OPTIN=1`, link `/MACHINE:X86 /DRIVER /SUBSYSTEM:NATIVE,6.01 /INTEGRITYCHECK /ENTRY:GsDriverEntry@8 /SAFESEH ...` (falling back to `/SAFESEH:NO` only if WDK `km\x86` `BufferOverflowK.lib` lacks SafeSEH tables) → `build\Win32\Release\ds_orca_uac2.sys`.
   - Update `driver/build_driver.cmd` to build both `x64` and `x86`, and update `driver/ds_orca_uac2.vcxproj` with `Win32` + `x64` configurations (`<TargetVersion>Windows7</TargetVersion>`, `0x0601`, `6.01`, `BufferOverflowK.lib`).

### 5.4 User-Mode Binaries (`asio/`, `panel/`, `tests/`)
- Lower `/D_WIN32_WINNT=0x0601 /DNTDDI_VERSION=0x06010000` and `/SUBSYSTEM:WINDOWS,6.01` (or `CONSOLE,6.01`) across:
  - `asio/build_asio.cmd` & `asio/ds_orca_asio.vcxproj` (`ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `asio_host_test64.exe`, `asio_host_test32.exe`)
  - `panel/build_panel.cmd`
  - `tests/build_vm_tools.cmd`
- **Dual-Arch Control Panel (`panel/`):**
  - Update `panel/panel_ui.manifest`: change `processorArchitecture="amd64"` to `processorArchitecture="*"` in both `<assemblyIdentity>` elements so the manifest binds ComCtl32 v6 on both x64 and x86.
  - Update `panel/build_panel.cmd` to compile both `build\x64\Release\ds_orca_panel.exe` and `build\Win32\Release\ds_orca_panel.exe` cleanly under `/W4 /WX /MT`.
  - Check `panel/*.cpp` for any x86 `/W4 /WX` warnings (e.g., `SetWindowLongPtr` / `GetWindowLongPtr` / pointer-size casts).
  - `asio/ds_orca_asio.cpp` panel discovery uses `KEY_WOW64_64KEY` when reading `HKLM\Software\DS-ORCA-MK3\PanelPath`; on native 32-bit Windows, Win32 ignores `KEY_WOW64_64KEY` and reads native `HKLM\Software\DS-ORCA-MK3\PanelPath` cleanly.
- **Dual-Arch VM Verification Tools (`tests/build_vm_tools.cmd`):**
  - Build both `build\wasapi_player64.exe` and `build\wasapi_player32.exe` (`6.01`) so `tests/vm_verify.ps1` works natively on both 64-bit and 32-bit Windows 7–11 VMs.

### 5.5 Multi-Arch INF (`pkg/ds_orca_uac2.inf`)
- Keep one INF at the bundle root (`ds_orca_uac2.inf`) supporting both architectures:
  - `[Manufacturer]`: `%MfgName% = DsOrca,NTx86,NTamd64`
  - `[SourceDisksNames.x86]`: `1 = %DiskName%,,,\x86`
  - `[SourceDisksNames.amd64]`: `1 = %DiskName%,,,\x64`
  - `[SourceDisksFiles]`: `ds_orca_uac2.sys = 1`
  - Duplicate `[DsOrca.NTamd64]`, `[DsOrca_Install.NTamd64]`, `.HW`, `.Services`, and `.Interfaces` as `.NTx86` sections referencing the same shared `CopyList`, `AddReg`, `HW.AddReg`, `Service_Inst`, and `Interfaces` sub-sections.
- Validate via `InfVerif /v` (must pass with 0 errors).

### 5.6 Dual-Cert Dual-Signing & Unified Bundle (`scripts/build_dist.ps1`)
- **Test Root Certificates (`build\cert\`):**
  - Reuse/generate **two** self-signed code-signing test roots without modifying `LocalMachine\Root` (cleaning `CurrentUser\My` in `finally`):
    1. `ds_orca_test_root_sha1.{pfx,cer}` (`Subject: CN=DS-ORCA MK3 Test Root (SHA-1)`, `-HashAlgorithm SHA1`, RSA-2048)
    2. `ds_orca_test_root.{pfx,cer}` (`Subject: CN=DS-ORCA MK3 Test Root`, `-HashAlgorithm SHA256`, RSA-2048)
- **Staged Bundle Layout (`dist\ds-orca-mk3-driver\`, 12 exact deliverables):**
  ```text
  dist\ds-orca-mk3-driver\
    ds_orca_uac2.inf
    ds_orca_uac2.cat
    ds_orca_asio64.dll
    ds_orca_asio32.dll
    ds_orca_test_root.cer
    ds_orca_test_root_sha1.cer
    install.bat
    uninstall.bat
    x64\
      ds_orca_uac2.sys
      ds_orca_panel.exe
    x86\
      ds_orca_uac2.sys
      ds_orca_panel.exe
  ```
- **Dual-Signing & Catalog Pipeline:**
  1. Dual-sign all 6 PE binaries **before** `Inf2Cat` so catalog hashes match the final signed PEs:
     - Pass 1 (Primary): `signtool sign /fd SHA1 /f ds_orca_test_root_sha1.pfx /p ds-orca-test <file>`
     - Pass 2 (Append): `signtool sign /as /fd SHA256 /f ds_orca_test_root.pfx /p ds-orca-test <file>`
  2. Run `InfVerif /v dist\ds-orca-mk3-driver\ds_orca_uac2.inf`.
  3. Run `Inf2Cat /driver:dist\ds-orca-mk3-driver /os:7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64`.
  4. Dual-sign `ds_orca_uac2.cat` with the same two passes (Pass 1 SHA-1 primary, Pass 2 SHA-256 appended).
  5. **Offline Signature Verification:** Update `Verify-OfflineSignature` to parse `signtool verify /pa /all /v` and assert **both** signatures exist with zero hash/corruption errors (Signature Index 0 chains to the SHA-1 root with SHA-1 digest; Signature Index 1 chains to the SHA-256 root with SHA-256 digest; `0x800B0109` untrusted-root allowed on clean host), and verify `ds_orca_uac2.inf`, `x64\ds_orca_uac2.sys`, and `x86\ds_orca_uac2.sys` against `ds_orca_uac2.cat`.

### 5.7 Multi-Arch Offline Installer & Uninstaller (`pkg/install.bat`, `pkg/uninstall.bat`)
- **Architecture detection:**
  - `IS_X64=1` if `%PROCESSOR_ARCHITECTURE%` is `AMD64` or `%PROCESSOR_ARCHITEW6432%` is defined; otherwise `IS_X64=0` (native 32-bit x86 Windows).
- **Certificate import (`install.bat`):**
  - Require both `ds_orca_test_root_sha1.cer` and `ds_orca_test_root.cer`, and import both into `LocalMachine\Root` and `LocalMachine\TrustedPublisher`.
  - Update the Test Signing warning banner to reference `Windows 7/8.1/10/11` (noting that x64 requires `bcdedit /set testsigning on`; x86 Win7 does not enforce KMCS test-signing the same way, though trusting both certs still avoids unsigned driver prompts).
- **PnP installation:** `pnputil -i -a ds_orca_uac2.inf` handles both x64 and x86 automatically via the multi-arch INF.
- **ASIO & Control Panel installation:**
  - On **x64 Windows (`IS_X64=1`)**: identical to `v1.2.0` — `ds_orca_asio64.dll` → `%SYS64%` (`regsvr32`), `ds_orca_asio32.dll` → `%SYS32%` (`SysWOW64`, `regsvr32`), `x64\ds_orca_panel.exe` → `%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe`, `reg add ... /reg:64`.
  - On **x86 Windows (`IS_X64=0`)**: `ds_orca_asio32.dll` → `%SystemRoot%\System32` (`regsvr32`), skip `ds_orca_asio64.dll`, `x86\ds_orca_panel.exe` → `%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe`, `reg add` without `/reg:64`.
- **Uninstaller (`uninstall.bat`):** Uses the same `IS_X64` detection to stop/delete the panel, delete registry keys (with `/reg:64` only on x64), unregister/remove `ds_orca_asio64.dll` + `ds_orca_asio32.dll` on x64 or `ds_orca_asio32.dll` from `System32` on x86, and delete the Driver Store OEM package via `pnputil -f -d`.

### 5.8 Static PE Audit (`tools/check_win81_imports.py`) & VM Verification (`tests/vm_verify.ps1`)
- **`tools/check_win81_imports.py`:**
  - Retain the filename so existing references remain valid.
  - Parse both **PE32+ (`0x8664`, magic `0x020B`)** and **PE32 (`0x014C`, magic `0x010B`)** binaries.
  - Lower the kernel OS & subsystem version ceiling from `(6, 3)` to `(6, 1)`.
  - Add Windows 8+ kernel exports to `FORBIDDEN_SYMBOLS` (`ExAllocatePoolWithTagPriority`, `MmAllocateContiguousNodeMemory`, `PoFxRegisterDevice`, `PoFxUnregisterDevice`, `PoFxActivateComponent`, `PoFxIdleComponent`, `PoFxCompleteIdleState`, `IoIsInitiator32bitProcess`, plus `IoIs32bitProcess` forbidden specifically on x86 `PE32`!).
  - Add a `--usermode` flag that validates PE subsystem/OS version `<= (6, 1)` on user-mode `.dll` and `.exe` binaries (`ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `x64\ds_orca_panel.exe`, `x86\ds_orca_panel.exe`).
  - Expand `--self-test` to cover clean Win7 x64 (`PE32+`) and x86 (`PE32`) pass cases plus synthetic `6.2`/`6.3` subsystem, Win8+/Win10+ import, x86 `IoIs32bitProcess`, and KMDF failure cases.
- **`tests/vm_verify.ps1`:**
  - Replace bare `$PSScriptRoot` fallback with PowerShell 2.0-compatible `Split-Path -Parent $MyInvocation.MyCommand.Path` (so it runs on unpatched Windows 7 RTM's PowerShell 2.0).
  - Support the 12-file `dist\ds-orca-mk3-driver\` layout (`x64\` and `x86\` subdirs + `ds_orca_test_root_sha1.cer`).
  - Detect `[IntPtr]::Size` (`8` vs `4`) at runtime: on x64 VMs, verify `x64\ds_orca_panel.exe`, `wasapi_player64.exe`, `asio_host_test64.exe`, and WOW64 `asio_host_test32.exe`; on x86 VMs, verify `x86\ds_orca_panel.exe`, `wasapi_player32.exe`, and `asio_host_test32.exe`.

---

## 6. Left to the Builder

- Exact extraction mechanics for getting `Include\10.0.22621.0\{km,shared}` and `Lib\10.0.22621.0\km\x86` out of Microsoft's WDK 22621 `wdksetup.exe /layout` MSIs into `.tools\toolchain\kits\` without host installation.
- Whether `km_x86` links `int64.lib` or `libcntpr.lib` (verified directly against the extracted WDK `10.0.22621.0\km\x86` directory) and whether `/SAFESEH` is accepted by all linked `km\x86` libs.
- Exact regex/parsing logic in `scripts/build_dist.ps1`'s `Verify-OfflineSignature` for dual-signature `signtool verify /pa /all /v` output.
- PowerShell 2.0 compatibility tweaks in `tests/vm_verify.ps1` beyond `$PSScriptRoot` (e.g., ensuring no PS 3.0+ cmdlet syntax breaks on Win7 RTM).

---

## 7. Verification Plan

### Automated Host Verification (`scripts\build_dist.ps1`)
- Builds `x64` & `x86` `ds_orca_uac2.sys`, `ds_orca_asio64.dll` & `ds_orca_asio32.dll`, `asio_host_test64/32.exe`, `x64` & `x86` `ds_orca_panel.exe`, `wasapi_player64/32.exe`, and `test_core64/32.exe`.
- Runs `test_core64`, `test_core32`, `asio_host_test64 --unit`, `asio_host_test32 --unit`, `wasapi_player64 --self-test`, `wasapi_player32 --self-test`, `x64\ds_orca_panel --self-test`, and `x86\ds_orca_panel --self-test`.
- Runs `check_win81_imports.py --self-test`, audits both `x64` and `x86` `ds_orca_uac2.sys` (`<= 6.1`, Win7-clean imports), and audits all user-mode PEs (`--usermode`, `<= 6.1`).
- Runs `InfVerif`, `Inf2Cat /os:7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64`, offline dual-signing (SHA-1 + SHA-256), offline dual-signature + catalog verification, and exact 12-file bundle check.

### Human-in-the-Loop Hardware & VM Beta Testing (`1.2.5.0`)
- **Unpatched Windows 7 RTM (Build 7600) x64 & x86 VMs / hardware:** `install.bat`, Device Manager (`MI_00 -> ds_orca_uac2`, no Code 52), WASAPI playback & capture, ASIO (`44.1–192 kHz`, `64–2048` buffer), tray panel UI/volume/Safe Mode, hot-unplug/replug, sleep/resume, and EHCI vs. vendor xHCI behavior.
- **Regression check on Windows 8.1 x64 and Windows 10/11 x64:** Confirm in-place upgrade from `1.2.0.0` → `1.2.5.0`, dual-signed v1 catalog acceptance, and identical audio/DAW/panel behavior.
