# DS-ORCA MK3 Windows Vista SP2 Support (`v27.0.0.1` Beta) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Backport the dual-arch `ds-orca-mk3-driver` stack from Windows 7 (`6.1`) to Windows Vista SP2 (`6.0`) as beta `v27.0.0.1` in a single unified 12-file offline bundle covering Vista SP2, 7, 8.1, 10, and 11 (x64 & x86).

**Architecture:** Remove the redundant `CDsOrcaPowerManagement` PortCls power wrapper (eliminating the Win7-only `PcUnregisterAdapterPowerManagement` import while keeping full power-transition handling in `DsOrcaPowerDispatch`), dynamically resolve `ChangeWindowMessageFilterEx` with a Vista `ChangeWindowMessageFilter` fallback in the tray panel, lower all PE target/subsystem versions from `6.01` to `6.00`, extend `Inf2Cat` with `Vista_X86,Vista_X64`, tighten the static PE auditor to ceiling `6.0`, and bump all version sites to `27.0.0.1`.

**Tech Stack:** Pure WDM + PortCls WaveRT (C11 / C++17, WDK `10.0.26100.0` x64 & `10.0.22621.0` x86), Win32/COM ASIO & tray panel (MSVC `14.44` `/MT` static CRT), Python 3 PE import auditor, PowerShell offline dual-cert SHA-1 + SHA-256 packaging pipeline (`InfVerif`, `Inf2Cat`, `signtool`).

**Spec:** `docs/superpowers/specs/2026-12-03-vista-sp2-support-design.md`

## Global Constraints

- Target PE ceiling: `MajorOperatingSystemVersion.MinorOperatingSystemVersion <= 6.0` and `MajorSubsystemVersion.MinorSubsystemVersion <= 6.0` on every `.sys`, `.dll`, and `.exe` (`NTDDI_VERSION=0x06000000`, `_WIN32_WINNT=0x0600`).
- Pure WDM + PortCls WaveRT only (zero KMDF), retaining `/DPOOL_NX_OPTIN=1`, `ExInitializeDriverRuntime(DrvRtPoolNxOptIn)`, `NonPagedPool`, `ExDefaultMdlProtection`, `BufferOverflowK.lib`, and `DsOrcaIs32BitClient`.
- Zero changes to `shared/dsorca_ioctl.h` struct layout/ABI (`dsorca_chk_*_size` static assertions unchanged), `core/` DSP/SRC/mixer, or USB UAC 2.0 protocol.
- Single unified 12-file offline bundle in `dist\ds-orca-mk3-driver\` with dual SHA-1 primary + SHA-256 appended signatures.
- Beta version `27.0.0.1` (`DSORCA_DRIVER_VERSION_PACKED = 0x1B000001u`, `DriverVer = 12/03/2026,27.0.0.1`). Do not update `README.md` or `AGENTS.md` until after live Vista SP2 hardware validation.

## Review Focus

1. `USER32.dll!ChangeWindowMessageFilterEx` imported statically or via delay-load in any user-mode PE crashes `ds_orca_panel.exe` on Vista launch → pinned in Task 1 (`FORBIDDEN_USERMODE_SYMBOLS` + self-test) and verified in Task 3.
2. `portcls.sys!PcUnregisterAdapterPowerManagement` (or other Win7+ kernel exports such as `KeQueryUnbiasedInterruptTime`) in x64/x86 `.sys` prevents driver load on Vista → pinned in Task 1 (`FORBIDDEN_SYMBOLS` + self-test) and verified in Task 2.
3. Any user-mode or kernel binary retaining `6.01` subsystem/OS headers (`asio_host_test*.exe`, `wasapi_player*.exe`, `ds_orca_panel.exe`, `ds_orca_asio*.dll`, `ds_orca_uac2.sys`) fails to launch on Vista → pinned in Task 1 (`(6, 0)` ceiling) and audited across all 10 binaries in Task 4.
4. `IRP_MN_SET_POWER` arriving above `PASSIVE_LEVEL` after removing `CDsOrcaPowerManagement` must still notify ASIO / clear `ClockConfigured` while only guarding `DsOrcaUsbStopAndDrain` by `KeGetCurrentIrql() == PASSIVE_LEVEL` → pinned in Task 2.
5. `Inf2Cat /os:Vista_X86,Vista_X64,...` rejecting `PnpLockdown = 1` or failing catalog generation/verification → pinned by running `InfVerif`, `Inf2Cat`, and offline catalog verification in Task 4.

---

### Task 1: Tighten Static PE Auditor to Windows Vista (`6.0`) Ceiling

**Files:**
- Modify: `tools/check_win81_imports.py`

**Interfaces:**
- Consumes: built PEs (for red-gate check).
- Produces: `tools/check_win81_imports.py` enforcing `(6, 0)` ceiling, kernel `FORBIDDEN_SYMBOLS` (including `PcUnregisterAdapterPowerManagement` and `KeQueryUnbiasedInterruptTime`), and user-mode `FORBIDDEN_USERMODE_SYMBOLS` (`ChangeWindowMessageFilterEx`).

- [ ] **Step 1: Update constants, validation, and `--self-test` in `tools/check_win81_imports.py`**

Make these targeted updates in `tools/check_win81_imports.py`:
- Lower version ceiling constants to `MAX_VISTA_MAJOR = 6`, `MAX_VISTA_MINOR = 0` and rename `_version_le_win7` → `_version_le_vista` (error messages reporting `Windows Vista ceiling (6.0)` and pass message `Windows Vista+ {arch}`).
- Add `"PcUnregisterAdapterPowerManagement"` and `"KeQueryUnbiasedInterruptTime"` to `FORBIDDEN_SYMBOLS`.
- Add `FORBIDDEN_USERMODE_SYMBOLS = frozenset({"ChangeWindowMessageFilterEx"})` and a helper `_validate_usermode_imports(table, kind, errors)` called in `audit_pe_bytes()` for both `res.imports` and `res.delay_imports` when `usermode=True`.
- Update `build_synthetic_pe64` / `build_synthetic_pe32` defaults from `(6, 1)` to `(6, 0)`.
- Update `run_self_test()` so it asserts:
  - Clean `(6, 0)` PE32+ and PE32 kernel PEs pass.
  - `(6, 1)` subsystem/OS kernel PE fails the `(6, 0)` ceiling.
  - Kernel import `portcls.sys!PcUnregisterAdapterPowerManagement` fails.
  - Existing Win8+, Win10+, KMDF, and x86 `IoIs32bitProcess` cases still pass/fail as expected.
  - `--usermode` PE32+/PE32 GUI/CUI `(6, 0)` passes, `(6, 1)` fails, and `USER32.dll!ChangeWindowMessageFilterEx` fails.

- [ ] **Step 2: Run `--self-test` and verify RED gate against current `6.1` builds**

Run: `python tools/check_win81_imports.py --self-test`
Expected: `PASS: ...` (exit code `0`).

Run: `python tools/check_win81_imports.py build/x64/Release/ds_orca_uac2.sys`
Expected: FAIL mentioning `6.1` ceiling and `PcUnregisterAdapterPowerManagement` (exit code `1`).

Run: `python tools/check_win81_imports.py --usermode build/x64/Release/ds_orca_panel.exe`
Expected: FAIL mentioning `6.1` ceiling and `ChangeWindowMessageFilterEx` (exit code `1`).

- [ ] **Step 3: Commit**

```bash
git add tools/check_win81_imports.py
git commit -m "test(audit): enforce Windows Vista 6.0 ceiling and ban Win7-only kernel/panel imports"
```

---

### Task 2: Kernel Driver Vista SP2 Compatibility, Power Cleanup & `27.0.0.1` Version Bump

**Files:**
- Modify: `shared/dsorca_ioctl.h:49,140`
- Modify: `tests/test_core.c:86`
- Modify: `driver/driver.h:359`
- Modify: `driver/adapter.cpp:178-269,555,569-592,816-820`
- Modify: `driver/build_driver.cmd:36,40,44-45`
- Modify: `driver/ds_orca_uac2.vcxproj:32-165`

**Interfaces:**
- Consumes: `tools/check_win81_imports.py` (Task 1).
- Produces: dual-arch `build\x64\Release\ds_orca_uac2.sys` and `build\Win32\Release\ds_orca_uac2.sys` at subsystem `6.00` with `DSORCA_DRIVER_VERSION_PACKED == 0x1B000001u` (`27.0.0.1`) and zero Win7-only imports.

- [ ] **Step 1: Bump packed driver version in `shared/dsorca_ioctl.h` and `tests/test_core.c`**

- In `shared/dsorca_ioctl.h`: set `#define DSORCA_DRIVER_VERSION_PACKED  0x1B000001u /* 27.0.0.1 */` and update the line-140 comment.
- In `tests/test_core.c`: update `TEST_ASSERT(DSORCA_DRIVER_VERSION_PACKED == 0x1B000001u);`.

- [ ] **Step 2: Remove `CDsOrcaPowerManagement` and tighten `DsOrcaPowerDispatch` in `driver/adapter.cpp` and `driver/driver.h`**

- Remove unused `PVOID AdapterPowerMgmt;` from `DSORCA_DEVICE_EXT` in `driver/driver.h`.
- Remove `CDsOrcaPowerManagement` (`driver/adapter.cpp:178-269`), `(VOID)PcUnregisterAdapterPowerManagement(DeviceObject);` (`driver/adapter.cpp:555`), and the `pwrMgmt` allocation + `PcRegisterAdapterPowerManagement` block (`driver/adapter.cpp:816-820`, plus its unused local `CDsOrcaPowerManagement* pwrMgmt;`).
- Update `DsOrcaPowerDispatch` (`driver/adapter.cpp:569-592`) so that on `irpSp->MinorFunction == IRP_MN_SET_POWER && irpSp->Parameters.Power.Type == DevicePowerState`:
  - When `DeviceState != PowerDeviceD0`: call `DsOrcaAsioNotifySurpriseRemoval(devExt);` unconditionally, and guard `DsOrcaUsbStopAndDrain(&devExt->UsbEngine);` with `if (KeGetCurrentIrql() == PASSIVE_LEVEL)`.
  - When `DeviceState == PowerDeviceD0`: set `devExt->UsbEngine.ClockConfigured = FALSE;` unconditionally.
  - Keep `DsOrcaDevExtRelease(devExt)` and `return g_PortClsPower(DeviceObject, Irp);`.

- [ ] **Step 3: Lower kernel build target to Vista (`0x0600` / `6.00`)**

- In `driver/build_driver.cmd`: change `/SUBSYSTEM:NATIVE,6.01` → `/SUBSYSTEM:NATIVE,6.00` and `/DNTDDI_VERSION=0x06010000 /D_WIN32_WINNT=0x0601` → `/DNTDDI_VERSION=0x06000000 /D_WIN32_WINNT=0x0600` (keeping `/DPOOL_NX_OPTIN=1` and `BufferOverflowK.lib`).
- In `driver/ds_orca_uac2.vcxproj`: change `<TargetVersion>Windows7</TargetVersion>` → `<TargetVersion>Vista</TargetVersion>`, `<_NT_TARGET_VERSION>0x0601</_NT_TARGET_VERSION>` → `0x0600`, `NTDDI_VERSION=0x06010000;_WIN32_WINNT=0x0601` → `NTDDI_VERSION=0x06000000;_WIN32_WINNT=0x0600`, and `<MinimumRequiredVersion>6.01</MinimumRequiredVersion>` → `6.00` across all 4 configs.

- [ ] **Step 4: Build dual-arch kernel drivers and run Vista `6.0` PE audit + core unit tests**

Run:
```powershell
cmd /d /c driver\build_driver.cmd
python tools/check_win81_imports.py --verbose build\x64\Release\ds_orca_uac2.sys
python tools/check_win81_imports.py --verbose build\Win32\Release\ds_orca_uac2.sys
```
Expected: Both `.sys` build cleanly (`/W4 /WX`), both audit `PASS: kernel PE compatible with Windows Vista+` with `subsystem=6.0, os=6.0`, and neither imports `PcUnregisterAdapterPowerManagement` or `PcRegisterAdapterPowerManagement`.

- [ ] **Step 5: Commit**

```bash
git add shared/dsorca_ioctl.h tests/test_core.c driver/driver.h driver/adapter.cpp driver/build_driver.cmd driver/ds_orca_uac2.vcxproj
git commit -m "feat(driver): target Windows Vista 6.0 and remove redundant PortCls power wrapper"
```

---

### Task 3: User-Mode Vista Compatibility (`ChangeWindowMessageFilterEx` Fallback) & `27.0.0.1` Beta Strings

**Files:**
- Modify: `panel/ds_orca_panel.cpp:301-306`
- Modify: `panel/panel_ui.cpp:352-357`
- Modify: `panel/panel_ui.manifest:4`
- Modify: `panel/build_panel.cmd:36,44`
- Modify: `asio/control_panel.rc:34-35,48,52`
- Modify: `asio/build_asio.cmd:41-42,49,58`
- Modify: `asio/ds_orca_asio.vcxproj:65-141`
- Modify: `tests/build_vm_tools.cmd:38,43`

**Interfaces:**
- Consumes: `tools/check_win81_imports.py --usermode` (Task 1) and `DSORCA_DRIVER_VERSION_PACKED` (Task 2).
- Produces: Vista-compatible `6.00` dual-arch `ds_orca_panel.exe`, `ds_orca_asio64/32.dll`, `asio_host_test64/32.exe`, and `wasapi_player64/32.exe`.

- [ ] **Step 1: Add dynamic `ChangeWindowMessageFilterEx` / Vista `ChangeWindowMessageFilter` fallback in `panel/ds_orca_panel.cpp`**

Add a file-local helper `static void AllowPanelWindowMessage(HWND hwnd, UINT msg)` in `panel/ds_orca_panel.cpp`:
- Look up `ChangeWindowMessageFilterEx` via `GetProcAddress(GetModuleHandleW(L"user32.dll"), "ChangeWindowMessageFilterEx")` using `typedef BOOL (WINAPI *PFN_ChangeWindowMessageFilterEx)(HWND, UINT, DWORD, void*);` and `constexpr DWORD kMsgFltAllow = 1u;` (so it compiles cleanly under `_WIN32_WINNT=0x0600` without Win7-guarded `PCHANGEFILTERSTRUCT`/`MSGFLT_ALLOW` declarations).
- If non-null, call `pfnEx(hwnd, msg, 1u, nullptr)`; otherwise call `ChangeWindowMessageFilter(msg, MSGFLT_ADD)`.
- Replace line 304 (`ChangeWindowMessageFilterEx(hwnd, app->wmShowPanel, MSGFLT_ALLOW, nullptr);`) with `AllowPanelWindowMessage(hwnd, app->wmShowPanel);`.

- [ ] **Step 2: Lower user-mode target/subsystem versions to `0x0600` / `6.00` and bump beta version strings to `27.0.0.1`**

- Lower `_WIN32_WINNT=0x0601` / `NTDDI_VERSION=0x06010000` → `0x0600` / `0x06000000` and `6.01` → `6.00` in `panel/build_panel.cmd`, `asio/build_asio.cmd`, `asio/ds_orca_asio.vcxproj`, and `tests/build_vm_tools.cmd`.
- Update `asio/control_panel.rc`: `FILEVERSION 27,0,0,1`, `PRODUCTVERSION 27,0,0,1`, `"FileVersion", "27.0.0.1"`, `"ProductVersion", "27.0.0.1"`.
- Update `panel/panel_ui.manifest`: `version="27.0.0.1"`.
- Update `panel/panel_ui.cpp` About tab labels:
  - `L"DS-ORCA MK3 USB Audio Driver \x2014 Version 27.0.0.1 (Beta)"`
  - x64: `L"Beta Build \x2014 Windows Vista SP2 / 7 / 8.1 / 10 / 11 (x64)"`
  - x86: `L"Beta Build \x2014 Windows Vista SP2 / 7 / 8.1 / 10 (x86)"`

- [ ] **Step 3: Build all user-mode binaries, run unit/self-tests, and run Vista `6.0` `--usermode` PE audits**

Run:
```powershell
cmd /d /c asio\build_asio.cmd
cmd /d /c panel\build_panel.cmd
cmd /d /c tests\build_vm_tools.cmd
build\asio_host_test64.exe --unit --dll build\x64\Release\ds_orca_asio64.dll
build\asio_host_test32.exe --unit --dll build\Win32\Release\ds_orca_asio32.dll
build\wasapi_player64.exe --self-test
build\wasapi_player32.exe --self-test
build\x64\Release\ds_orca_panel.exe --self-test
build\Win32\Release\ds_orca_panel.exe --self-test
python tools/check_win81_imports.py --usermode build\x64\Release\ds_orca_asio64.dll
python tools/check_win81_imports.py --usermode build\Win32\Release\ds_orca_asio32.dll
python tools/check_win81_imports.py --usermode build\x64\Release\ds_orca_panel.exe
python tools/check_win81_imports.py --usermode build\Win32\Release\ds_orca_panel.exe
python tools/check_win81_imports.py --usermode build\wasapi_player64.exe
python tools/check_win81_imports.py --usermode build\wasapi_player32.exe
python tools/check_win81_imports.py --usermode build\asio_host_test64.exe
python tools/check_win81_imports.py --usermode build\asio_host_test32.exe
```
Expected: All builds clean (`/W4 /WX`), all unit/self-tests pass, and all 8 `--usermode` PE audits report `PASS` at `subsystem=6.0, os=6.0` with zero `ChangeWindowMessageFilterEx` imports.

- [ ] **Step 4: Commit**

```bash
git add panel/ds_orca_panel.cpp panel/panel_ui.cpp panel/panel_ui.manifest panel/build_panel.cmd asio/control_panel.rc asio/build_asio.cmd asio/ds_orca_asio.vcxproj tests/build_vm_tools.cmd
git commit -m "feat(usermode): target Windows Vista 6.0 with ChangeWindowMessageFilter fallback (v27.0.0.1 beta)"
```

---

### Task 4: Packaging (`Inf2Cat` Vista Targets), Installer Messaging & Full Offline Build Verification

**Files:**
- Modify: `pkg/ds_orca_uac2.inf:12` (and line 13 only if `Inf2Cat` rejects `PnpLockdown = 1` for Vista)
- Modify: `pkg/install.bat:89`
- Modify: `scripts/build_dist.ps1:6,11,17,354,360-369,430-431`

**Interfaces:**
- Consumes: All Vista `6.0` kernel/user-mode builds and auditor from Tasks 1–3.
- Produces: Signed, verified 12-file offline bundle `dist\ds-orca-mk3-driver\` for Vista SP2 / 7 / 8.1 / 10 / 11 (x64 & x86).

- [ ] **Step 1: Update INF `DriverVer`, installer banner, and `scripts/build_dist.ps1` `Inf2Cat` OS list**

- In `pkg/ds_orca_uac2.inf`: update `DriverVer = 12/03/2026,27.0.0.1`.
- In `pkg/install.bat`: update line 89 warning text from `64-bit Windows 7/8.1/10/11` → `64-bit Windows Vista/7/8.1/10/11` and line 116 comment to `Windows Vista+`.
- In `scripts/build_dist.ps1`: update `$osTarget` to `'Vista_X86,Vista_X64,7_X86,7_X64,6_3_X86,6_3_X64,10_X86,10_X64'` and update script comments/audit step labels from `Win7+ (6.1)` to `Vista+ (6.0)`.

- [ ] **Step 2: Run full end-to-end build, audit, `InfVerif`, `Inf2Cat`, and offline dual-signature verification**

Run:
```powershell
powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1
python tools/uac2_probe.py --self-test
```
Expected: `=== BUILD & PACKAGING SUCCEEDED ===` with `InfVerif`, `Inf2Cat /os:Vista_X86,Vista_X64,...`, all unit/self-tests, all 10 Vista `6.0` PE audits, dual SHA-1 + SHA-256 PE & `.cat` `SignedCms` checks, and exact 12 deliverables in `dist\ds-orca-mk3-driver\` passing. *(If `Inf2Cat` rejects `PnpLockdown = 1` under `Vista_X86,Vista_X64`, remove `PnpLockdown = 1` from `pkg/ds_orca_uac2.inf` and re-run `build_dist.ps1` to verify both `InfVerif` and `Inf2Cat` pass.)*

- [ ] **Step 3: Commit**

```bash
git add pkg/ds_orca_uac2.inf pkg/install.bat scripts/build_dist.ps1
git commit -m "chore(pkg): add Vista x64/x86 Inf2Cat targets and bump bundle to v27.0.0.1 beta"
```
