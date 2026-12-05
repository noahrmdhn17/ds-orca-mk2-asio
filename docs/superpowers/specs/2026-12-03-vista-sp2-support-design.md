# DS-ORCA MK3 Windows Vista SP2 Support (`v27.0.0.1` Beta) — Design

**Date:** 2026-12-03  
**Size:** Small change  
**Status:** Approved

---

## 1. Intent & Why

Extend the `v27.0.0.0` `ds-orca-mk3-driver` stack backward from Windows 7 to **Windows Vista SP2** (specifically targeting a 64-bit Intel Core 2 Duo "Merom" PC running Vista SP2 x64 + FL Studio 21, while keeping full dual-arch x64 & x86 coverage across Vista SP2, 7, 8.1, 10, and 11), versioned as beta **`27.0.0.1`** per the CalVer 4th-segment beta convention.

---

## 2. Goals, Non-Goals & Anti-Goals

- **Goals:**
  - Single unified 12-file offline bundle (`dist\ds-orca-mk3-driver\`) installing and running cleanly on **Windows Vista SP2, 7, 8.1, 10, and 11** (x64 & x86), upgrading in place over `27.0.0.0`.
  - Remove the only two hard Windows 7-only imports found across all kernel and user-mode PEs (`portcls.sys!PcUnregisterAdapterPowerManagement` and `USER32.dll!ChangeWindowMessageFilterEx`).
  - Lower all PE subsystems and target macros to **`6.00` / `0x0600`** (`NTDDI_VISTA`), prepend **`Vista_X86,Vista_X64`** to `Inf2Cat`, and tighten `tools/check_win81_imports.py` to enforce the `6.0` ceiling and ban both post-Vista imports.
  - Bump all version sites consistently to **`27.0.0.1`** (`DSORCA_DRIVER_VERSION_PACKED = 0x1B000001u`).
- **Non-Goals:**
  - Windows XP support, Vista RTM-specific workarounds (WaveRT event notifications require SP1/SP2, though base `IMiniportWaveRTStream` remains intact), or pre-SSE2 `/arch:IA32` x86 builds (Merom Core 2 Duo supports SSE2/SSE3/SSSE3; MSVC default x64/x86 codegen is baseline SSE2).
  - Any changes to USB UAC 2.0 protocol, isochronous URB rings, core DSP/SRC/mixer, or `shared/dsorca_ioctl.h` struct layout/ABI.
  - Updating public release docs (`README.md`, `AGENTS.md`) until after live Vista SP2 hardware validation.
- **Anti-Goals:**
  - Regressing runtime NX pool/MDL hardening (`POOL_NX_OPTIN=1` + `ExInitializeDriverRuntime(DrvRtPoolNxOptIn)`) on Windows 8.1–11, breaking dual SHA-1 + SHA-256 signing, or introducing `PcRegisterAdapterPowerManagement` teardown asymmetry on Windows 7–11.

---

## 3. Constraints & Verified Findings

- **Kernel (`ds_orca_uac2.sys`, x64 & x86):** Every existing import in `ntoskrnl.exe` (including `PsAcquireProcessExitSynchronization` / `PsReleaseProcessExitSynchronization`), `HAL.dll`, `USBD.SYS`, and `portcls.sys` exists on Vista SP2 **except** `portcls.sys!PcUnregisterAdapterPowerManagement` (`driver/adapter.cpp:555`).
- **User-mode (`ds_orca_asio64/32.dll`, `ds_orca_panel.exe`):** Static `/MT` linking removes any `ucrtbase.dll` / `KB2999226` dependency. Every static import (`AVRT.dll`, `RegDeleteTreeW`, `CancelIoEx`, `GetTickCount64`, `SetProcessDPIAware`, `InitializeCriticalSectionEx`, `Fls*`) exists on Vista **except** `USER32.dll!ChangeWindowMessageFilterEx` (`panel/ds_orca_panel.cpp:304`).
- **Toolchain & Packaging:** Local WDK `10.0.26100.0` `Inf2Cat.exe` explicitly supports `Vista_X86` and `Vista_X64`; WDK `10.0.26100.0` & `10.0.22621.0` headers support `NTDDI_VISTA` (`0x06000000`); `scripts/build_dist.ps1` already dual-signs (SHA-1 primary + SHA-256 appended) for Vista x64 KMCS (`bcdedit /set testsigning on`) and x86.

---

## 4. Approaches Considered

### Approach 1 (Selected): Remove `CDsOrcaPowerManagement` and rely on `DsOrcaPowerDispatch` (`IRP_MJ_POWER`)
- Remove `CDsOrcaPowerManagement`, `PcRegisterAdapterPowerManagement`, and `PcUnregisterAdapterPowerManagement` from `driver/adapter.cpp` (and the unused `AdapterPowerMgmt` field in `driver/driver.h`), keeping all sleep/resume handling in `DsOrcaPowerDispatch` before forwarding to `g_PortClsPower`.
- **Why selected:** `DsOrcaPowerDispatch` already performs 100% of `CDsOrcaPowerManagement::PowerChangeState`'s work (`DsOrcaAsioNotifySurpriseRemoval`, `DsOrcaUsbStopAndDrain` when leaving D0 at `PASSIVE_LEVEL`, and `ClockConfigured = FALSE` on returning to D0), and `QueryPowerChangeState` / `QueryDeviceCapabilities` only returned `STATUS_SUCCESS` (PortCls's default). Eliminates both the Vista missing import and any register/unregister asymmetry on Win7–11.
- **Trade-off:** Sleep/resume relies solely on `DsOrcaPowerDispatch` + PortCls's default `g_PortClsPower`; requires sleep/resume verification on Vista SP2 and Win7+.

### Approach 2 (Rejected): Keep `PcRegisterAdapterPowerManagement` and omit `PcUnregisterAdapterPowerManagement`
- Keep `CDsOrcaPowerManagement` registered and rely on PortCls releasing it during `IRP_MN_REMOVE_DEVICE` teardown.
- **Why rejected:** Drops Microsoft-recommended explicit power-management unregistration on Windows 7–11 for a callback object whose logic is already duplicated in `DsOrcaPowerDispatch`.

*(Also rejected: separate Vista-only `.sys` bundle and manual PE export-table walking of `portcls.sys`.)*

---

## 5. Planned Changes

1. **Kernel power cleanup (`driver/adapter.cpp`, `driver/driver.h`):** Remove `CDsOrcaPowerManagement`, `PcRegisterAdapterPowerManagement`, `PcUnregisterAdapterPowerManagement`, and `AdapterPowerMgmt`; ensure `DsOrcaPowerDispatch` notifies ASIO / clears `ClockConfigured` for any `IRP_MN_SET_POWER` `DevicePowerState` transition and guards `DsOrcaUsbStopAndDrain` with `KeGetCurrentIrql() == PASSIVE_LEVEL` (matching prior `PowerChangeState` semantics).
2. **Panel UIPI fallback (`panel/ds_orca_panel.cpp`):** Dynamically resolve `ChangeWindowMessageFilterEx` from `user32.dll` via `GetProcAddress`, falling back to `ChangeWindowMessageFilter(app->wmShowPanel, MSGFLT_ADD)` on Vista.
3. **Target macros & PE subsystem `6.00`:** Lower `0x0601` / `6.01` → `0x0600` / `6.00` (`NTDDI_VERSION=0x06000000`, `_WIN32_WINNT=0x0600`) across `driver/build_driver.cmd`, `driver/ds_orca_uac2.vcxproj`, `asio/build_asio.cmd`, `asio/ds_orca_asio.vcxproj`, `panel/build_panel.cmd`, and `tests/build_vm_tools.cmd`.
4. **Catalog & installer (`scripts/build_dist.ps1`, `pkg/install.bat`, `pkg/ds_orca_uac2.inf`):** Add `Vista_X86,Vista_X64` to `Inf2Cat`'s `/os:` list, verify `PnpLockdown = 1` passes `Inf2Cat` / `InfVerif` (adjust only if `Inf2Cat` rejects it for Vista), and update `install.bat`'s Test Signing message to include Vista.
5. **Static PE auditor (`tools/check_win81_imports.py`):** Lower OS/subsystem ceiling from `(6, 1)` to `(6, 0)`, add `PcUnregisterAdapterPowerManagement` to kernel `FORBIDDEN_SYMBOLS`, add `ChangeWindowMessageFilterEx` to a user-mode forbidden-imports check, and update `--self-test` accordingly.
6. **Beta version bump (`27.0.0.1`):** Update `pkg/ds_orca_uac2.inf` (`DriverVer = 12/03/2026,27.0.0.1`), `shared/dsorca_ioctl.h` (`0x1B000001u`), `tests/test_core.c`, `asio/control_panel.rc`, `panel/panel_ui.manifest`, and `panel/panel_ui.cpp` (`Version 27.0.0.1 (Beta)`, `Windows Vista SP2 / 7 / 8.1 / 10 / 11`).

---

## 6. Left to the Builder

- Verify whether `Inf2Cat /os:Vista_X86,Vista_X64,...` accepts `PnpLockdown = 1` in `pkg/ds_orca_uac2.inf` without error, and whether `ds_orca_uac2.vcxproj` `<TargetVersion>` needs `Vista` or a compatible WDK property.
- Exact `--self-test` cases in `tools/check_win81_imports.py` covering `(6, 0)` pass, `(6, 1)` fail, `PcUnregisterAdapterPowerManagement` kernel ban, and `ChangeWindowMessageFilterEx` user-mode ban.
- Run full `powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1`, then hand off to the user for live Vista SP2 x64 (Merom Core 2 Duo + FL Studio 21 + sleep/resume) and Windows 7–11 regression testing.
