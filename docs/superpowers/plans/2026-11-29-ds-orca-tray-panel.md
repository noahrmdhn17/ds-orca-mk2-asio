# DS-ORCA MK3 System-Tray Control Panel Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a native Windows 8.1/10/11 (x64) Thesycon-style 5-tab system-tray control panel (`ds_orca_panel.exe`) with Focusrite-style active DAW awareness, real kernel Safe Mode, Windows Core Audio volume sync, MIT open-source disclosure, and non-exclusive kernel telemetry (`\ctrl`) without disrupting Pro Tools 12.5's *Playback Engine* buffer control.

**Architecture:** Extend `ds_orca_uac2.sys` with a separate non-exclusive `GUID_DEVINTERFACE_DSORCA_CONTROL` (`\ctrl`) device interface, cached USB device/string descriptors, active ASIO client PID/name tracking (cleared on `IRP_MJ_CLEANUP`), and Safe Mode URB ring depth (`6` normal vs `10` Safe Mode, `+4 ms` latency). Keep `CDsOrcaAsio::getBufferSize()` advertising `64..2048` (Option B), sync `createBuffers()` back to `HKCU`, watch an external config-change event for `kAsioResetRequest`, and hand off `IASIO::controlPanel()` to `ds_orca_panel.exe`. Build `ds_orca_panel.exe` in pure Win32/C++ (`/MT`, `6.03` subsystem, Common Controls v6) and integrate it into `scripts/build_dist.ps1`, `pkg/install.bat`, and `pkg/uninstall.bat`.

**Tech Stack:** C11/C++17 WDM/PortCls (`NTDDI_WINBLUE` / `_WIN32_WINNT=0x0603`), Win32 GUI (`ComCtl32`, `Shell32`, `SetupAPI`, `Ole32` Core Audio `IAudioEndpointVolume`), MSVC portable toolchain (`scripts/toolchain_env.cmd`), PowerShell 4.0+ / Batch packaging.

**Spec:** [docs/superpowers/specs/2026-11-29-ds-orca-tray-panel-design.md](../specs/2026-11-29-ds-orca-tray-panel-design.md)

## Global Constraints

- **Windows 8.1 ABI Floor:** `_WIN32_WINNT=0x0603`, `NTDDI_VERSION=0x06030000`, `/SUBSYSTEM:NATIVE,6.03` for `ds_orca_uac2.sys` (passing `tools/check_win81_imports.py`), `/SUBSYSTEM:WINDOWS,6.03` and static `/MT` CRT for `ds_orca_panel.exe` (zero Win10-only DLL imports, zero `.NET`/WebView2/VC++ redist dependencies).
- **Pure WDM / Zero KMDF / Zero Floats in DPCs:** All kernel additions use `NonPagedPoolNx`, `ExAllocatePoolWithTag` (never `ExAllocatePool2`), strict lock ordering `AsioSlot.Mutex -> UsbEngine.ControlMutex -> spinlocks`, and integer-only math.
- **Backwards-Compatible ASIO Interface:** `GUID_DEVINTERFACE_DSORCA_ASIO` (`\asio`) remains strictly single-entry and single-owner; `GUID_DEVINTERFACE_DSORCA_CONTROL` (`\ctrl`) is registered separately.
- **Option B Buffer Ownership:** `CDsOrcaAsio::getBufferSize()` continues reporting `minSize = 64, maxSize = 2048, preferredSize = reg, granularity = -1`; `createBuffers()` writes the host-selected `bufferSize` back to `HKCU\Software\DS-ORCA-MK3\ASIO\BufferSamples` without triggering `kAsioResetRequest`.
- **Hardware-True Volume Controls:** `Speakers` (`FU 0x09`) exposes Master + Left + Right + Mute; `Line` (`FU 0x0B`) exposes Master + Mute only (no software DSP trim).
- **Clean Build & Offline Signing:** `/W4 /WX` with 0 warnings across all targets; `scripts/build_dist.ps1` SHA-256 test-signs all binaries (`ds_orca_uac2.sys`, `ds_orca_uac2.cat`, `ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `ds_orca_panel.exe`) and leaves zero test certificates in host stores.

## Review Focus

1. **Active DAW Crash (`TerminateProcess`) Cleanup:** If a DAW crashes while holding `\asio`, `DsOrcaAsioResetSlotLocked` (`IRP_MJ_CLEANUP`) must immediately clear `ClientPid`, `ClientBits`, and `ClientName` so `ds_orca_panel.exe` reverts from `ASIO: ProTools.exe` to `Ready` within one poll cycle — pinned by Task 2 & Task 5 tests.
2. **PnP Safe-Removal / Uninstall Handle Contention:** An open `\ctrl` handle held by `ds_orca_panel.exe` must never block `uninstall.bat` or USB safe eject (`DBT_DEVICEQUERYREMOVE` immediately closes `\ctrl` and `uninstall.bat` runs `ds_orca_panel.exe --exit` before `pnputil -f -d`) — pinned by Task 4 & Task 5 tests.
3. **Host-vs-Panel Buffer Size Feedback Loop:** Writing Pro Tools' active `bufferSize` back to `HKCU` in `CDsOrcaAsio::createBuffers()` must **not** increment `ConfigGeneration` or signal `Local\DsOrcaAsioConfigChangedEvent`, avoiding an infinite `kAsioResetRequest` loop — pinned by Task 3 unit tests.
4. **32-Bit WOW64 DAW Opening 64-Bit Tray Panel:** A 32-bit ASIO host (`ds_orca_asio32.dll`) calling `IASIO::controlPanel()` must read `HKLM\Software\DS-ORCA-MK3\PanelPath` using `KEY_WOW64_64KEY` so WOW64 registry redirection does not fail to locate `ds_orca_panel.exe` — pinned by Task 3 `asio_host_test32 --unit`.
5. **High-DPI & Disconnected UI Safety:** Opening `ds_orca_panel.exe` when the DS-ORCA MK3 is unplugged (or unplugging mid-session) must never crash, divide by zero in latency ms formatting, or leave stale Core Audio volume pointers — pinned by Task 4 `ds_orca_panel.exe --self-test`.

---

## File Structure

- **Modify:** `shared/dsorca_ioctl.h` — `GUID_DEVINTERFACE_DSORCA_CONTROL`, `\ctrl` constants, IOCTLs `0x807`–`0x80A`, fixed-width structs + size assertions.
- **Modify:** `tests/test_core.c` — ABI struct size/offset assertions for new IOCTL structs.
- **Modify:** `driver/driver.h`, `driver/adapter.cpp`, `driver/asio_iface.cpp`, `driver/usb_uac2.c`, `driver/usb_isoch.c`, `driver/topology.cpp` — `\ctrl` routing, cached USB device/string descriptors, active DAW client info, Safe Mode (`6` vs `10` URBs, `+4 ms` latency), and master-only `CAP_VOLUME` `BASICSUPPORT`.
- **Modify:** `asio/ds_orca_asio.cpp`, `asio/control_panel.{h,cpp}`, `tests/asio_host_test.cpp` — Client process info IOCTL, Safe Mode startup push, `createBuffers()` registry writeback, external config watcher, `IASIO::controlPanel()` handoff + fallback, and unit tests.
- **Create:** `LICENSE` (MIT), `panel/resource.h`, `panel/panel_backend.{h,cpp}`, `panel/volume_endpoint.{h,cpp}`, `panel/panel_ui.{h,cpp,rc,manifest}`, `panel/ds_orca_panel.cpp`, `panel/build_panel.cmd`.
- **Modify:** `scripts/build_dist.ps1`, `pkg/install.bat`, `pkg/uninstall.bat`, `tests/vm_verify.ps1`, `README.md`.

---

### Task 1: Shared Control ABI (`shared/dsorca_ioctl.h`) & Core ABI Tests

**Files:**
- Modify: `shared/dsorca_ioctl.h:30-131`
- Modify: `tests/test_core.c`

**Interfaces:**
- Produces:
  - `GUID_DEVINTERFACE_DSORCA_CONTROL` (`{8E6F4A23-5C19-4D7B-9E42-1F7A38C4D502}`)
  - `DSORCA_CTRL_REF_STRING` (`L"ctrl"`), `DSORCA_CTRL_DEVICE_SUFFIX` (`L"\\ctrl"`)
  - `DSORCA_DRIVER_VERSION_PACKED` (`0x00010100u` for `1.1.0`)
  - `IOCTL_DSORCA_GET_DEVICE_INFO` (`0x807`), `IOCTL_DSORCA_SET_SAFE_MODE` (`0x808`), `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO` (`0x809`), `IOCTL_DSORCA_RESET_XRUNS` (`0x80A`)
  - `DSORCA_DEVICE_INFO` (`552` bytes), `DSORCA_SAFE_MODE_REQ` (`4` bytes), `DSORCA_ASIO_CLIENT_INFO_REQ` (`136` bytes)

- [ ] **Step 1: Write failing ABI assertions in `tests/test_core.c`**

Add assertions inside `test_ioctl_abi_sizes()` verifying:
```c
assert(sizeof(DSORCA_DEVICE_INFO) == 552u);
assert(sizeof(DSORCA_SAFE_MODE_REQ) == 4u);
assert(sizeof(DSORCA_ASIO_CLIENT_INFO_REQ) == 136u);
assert(offsetof(DSORCA_DEVICE_INFO, manufacturer) == 40u);
assert(offsetof(DSORCA_DEVICE_INFO, asio_client_name) == 424u);
```

- [ ] **Step 2: Run x64 core test build to verify failure**

Run: `cmd /c "call scripts\toolchain_env.cmd x64 && cl /nologo /W4 /WX /std:c11 /I. core\uac2_desc.c core\cadence.c core\pcm24.c core\mixer_src.c tests\test_core.c /Fe:build\test_core64.exe"`
Expected: FAIL with undeclared `DSORCA_DEVICE_INFO` / `DSORCA_SAFE_MODE_REQ` / `DSORCA_ASIO_CLIENT_INFO_REQ`.

- [ ] **Step 3: Add control GUID, IOCTLs `0x807`–`0x80A`, and structs to `shared/dsorca_ioctl.h`**

Define `GUID_DEVINTERFACE_DSORCA_CONTROL`, `DSORCA_CTRL_REF_STRING`, `DSORCA_CTRL_DEVICE_SUFFIX`, `DSORCA_DRIVER_VERSION_PACKED`, `IOCTL_DSORCA_GET_DEVICE_INFO`, `IOCTL_DSORCA_SET_SAFE_MODE`, `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO`, `IOCTL_DSORCA_RESET_XRUNS`, and the three structs (with `uint16_t` UTF-16 or `WCHAR` `64`-char arrays ensuring identical `552` / `4` / `136` byte sizes on both x64 and x86 MSVC, plus compile-time `dsorca_chk_*_size` typedef assertions).

- [ ] **Step 4: Build and run `test_core64.exe` and `test_core32.exe`**

Run:
```cmd
cmd /c "call scripts\toolchain_env.cmd x64 && cl /nologo /W4 /WX /std:c11 /I. core\uac2_desc.c core\cadence.c core\pcm24.c core\mixer_src.c tests\test_core.c /Fe:build\test_core64.exe && build\test_core64.exe"
cmd /c "call scripts\toolchain_env.cmd x86 && cl /nologo /W4 /WX /std:c11 /I. core\uac2_desc.c core\cadence.c core\pcm24.c core\mixer_src.c tests\test_core.c /Fe:build\test_core32.exe && build\test_core32.exe"
```
Expected: `ALL CORE TESTS PASSED` on both x64 and x86 with 0 warnings.

- [ ] **Step 5: Commit**

```bash
git add shared/dsorca_ioctl.h tests/test_core.c
git commit -m "feat(abi): add non-exclusive control interface GUID, device info, safe mode, and client IOCTLs"
```

---

### Task 2: Kernel `\ctrl` Interface, Cached USB Descriptors, Active DAW Tracking, Real Safe Mode & `CAP_VOLUME` Alignment

**Files:**
- Modify: `driver/driver.h:30-124, 217-261, 332-345`
- Modify: `driver/adapter.cpp:313-485, 627-655`
- Modify: `driver/asio_iface.cpp:250-335, 628-843`
- Modify: `driver/usb_uac2.c:785-875`
- Modify: `driver/usb_isoch.c:436-560`
- Modify: `driver/topology.cpp:304-380, 443-476`

**Interfaces:**
- Consumes: Task 1's `GUID_DEVINTERFACE_DSORCA_CONTROL`, `DSORCA_CTRL_REF_STRING`, IOCTLs `0x807`–`0x80A`, and structs.
- Produces:
  - `DSORCA_CTRL_FILE_MAGIC` (`0x4354524C4D4B3302ULL`) non-exclusive `\ctrl` handle dispatch (`DsOrcaCtrlHandleCreate`, `DsOrcaCtrlHandleCleanup`, `DsOrcaCtrlHandleIoctl`).
  - Cached `VendorId`, `ProductId`, `BcdDevice`, `ManufacturerStr[64]`, `ProductStr[64]`, `SerialNumberStr[64]` on `DSORCA_USB_ENGINE`.
  - `volatile LONG SafeModeEnabled` on `DSORCA_USB_ENGINE` (`DSORCA_URB_RING_NORMAL_DEPTH = 6u`, `DSORCA_URB_RING_MAX_DEPTH = 10u`, `ActiveRingDepth = SafeModeEnabled ? 10u : 6u`).
  - `ClientPid`, `ClientBits`, `ClientName[64]` on `DSORCA_ASIO_SLOT`, cleared in `DsOrcaAsioResetSlotLocked`.

- [ ] **Step 1: Extend `driver/driver.h` data structures and prototypes**

Add `DSORCA_URB_RING_NORMAL_DEPTH = 6u`, `DSORCA_URB_RING_MAX_DEPTH = 10u`, `ActiveRingDepth`, `SafeModeEnabled`, cached USB descriptor fields (`VendorId`, `ProductId`, `BcdDevice`, `ManufacturerStr[64]`, `ProductStr[64]`, `SerialNumberStr[64]`), `DSORCA_CTRL_FILE_MAGIC`, `CtrlInterfaceSymLink`, `CtrlInterfaceEnabled`, `CtrlOpenCount`, `ClientPid`/`ClientBits`/`ClientName[64]` on `DSORCA_ASIO_SLOT`, and `DsOrcaCtrlHandleCreate`/`Cleanup`/`Ioctl` prototypes.

- [ ] **Step 2: Cache USB device & string descriptors in `driver/usb_uac2.c` and support Safe Mode ring depth in `driver/usb_isoch.c`**

In `DsOrcaUsbInit` (`driver/usb_uac2.c`), query the 18-byte `USB_DEVICE_DESCRIPTOR` via `UsbBuildGetDescriptorRequest` (`USB_DEVICE_DESCRIPTOR_TYPE`), then query `LANGID` (`0x0409` fallback first entry) and fetch non-zero `iManufacturer`, `iProduct`, `iSerialNumber` string descriptors into `ManufacturerStr`/`ProductStr`/`SerialNumberStr` with safe fallbacks (`L"Dolphin Sound"`, `L"DS-ORCA MK3"`, `L""`).
In `driver/usb_isoch.c`, size `OutRing`/`InRing` to `DSORCA_URB_RING_MAX_DEPTH` (`10u`), latch `Engine->ActiveRingDepth = (InterlockedCompareExchange(&Engine->SafeModeEnabled, 0, 0) != 0) ? DSORCA_URB_RING_MAX_DEPTH : DSORCA_URB_RING_NORMAL_DEPTH` in `DsOrcaIsochStartLocked`, and loop up to `ActiveRingDepth` (always freeing/cancelling across `DSORCA_URB_RING_MAX_DEPTH` cleanly).

- [ ] **Step 3: Wire `\ctrl` device interface & routing in `driver/adapter.cpp` and handlers in `driver/asio_iface.cpp`**

In `driver/adapter.cpp`: register/enable/disable `GUID_DEVINTERFACE_DSORCA_CONTROL` (`L"ctrl"`) alongside `AsioInterfaceSymLink`; route exact `\ctrl` creates to `DsOrcaCtrlHandleCreate` (non-exclusive, `DsOrcaDevExtAddRef` on `FsContext2`, `DSORCA_CTRL_FILE_MAGIC` on `FsContext`), and route `\ctrl` `CLEANUP`/`CLOSE`/`DEVICE_CONTROL` cleanly (rejecting relative opens off `\ctrl`).
In `driver/asio_iface.cpp`:
- Record `ClientPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId()`, `ClientBits = IoIs32bitProcess(Irp) ? 32u : 64u`, default `ClientName = L"ASIO Host"` in `DsOrcaAsioHandleCreate`, and zero them in `DsOrcaAsioResetSlotLocked` (Review Focus #1).
- Implement `IOCTL_DSORCA_GET_DEVICE_INFO`, `IOCTL_DSORCA_SET_SAFE_MODE`, `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO` (exclusive `\asio` owner only, forcing null terminator), and `IOCTL_DSORCA_RESET_XRUNS`.
- In `IOCTL_DSORCA_GET_CAPS`, add `safeExtra = (safeMode ? ((rate * 4u + 999u) / 1000u) : 0u)` to `input_latency_samples` and `output_latency_samples`.
- In `DsOrcaCtrlHandleIoctl`, allow only `GET_CAPS`, `GET_STATUS`, `GET_DEVICE_INFO`, `SET_SAFE_MODE`, `RESET_XRUNS` and return `STATUS_ACCESS_DENIED` for all other IOCTLs.

- [ ] **Step 4: Align `DSORCA_TOPO_NODE_CAP_VOLUME` to Master-only in `driver/topology.cpp`**

In `driver/topology.cpp:366` (`KSPROPERTY_TYPE_BASICSUPPORT` for `DSORCA_TOPO_NODE_CAP_VOLUME`), remove `KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_MULTICHANNEL` (setting `KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_UNIFORM` instead) so Windows Core Audio (`IAudioEndpointVolume`) accurately exposes master-only hardware volume for `FU 0x0B`.

- [ ] **Step 5: Build driver and run static Windows 8.1 PE import audit**

Run:
```cmd
cmd /c "driver\build_driver.cmd"
python tools\check_win81_imports.py --verbose build\x64\Release\ds_orca_uac2.sys
```
Expected: 0 compiler/linker warnings and `PASS: all imports compatible with Windows 8.1 x64 (subsystem=6.3, os=6.3, ...)`.

- [ ] **Step 6: Commit**

```bash
git add driver/driver.h driver/adapter.cpp driver/asio_iface.cpp driver/usb_uac2.c driver/usb_isoch.c driver/topology.cpp
git commit -m "feat(driver): add non-exclusive ctrl interface, USB descriptor cache, DAW tracking, safe mode, and master-only capture vol"
```

---

### Task 3: ASIO COM DLL Integration (`asio/` & `tests/asio_host_test.cpp`)

**Files:**
- Modify: `asio/control_panel.h`, `asio/control_panel.cpp`
- Modify: `asio/ds_orca_asio.cpp:179-260, 423-455, 658-720, 873-915`
- Modify: `tests/asio_host_test.cpp`

**Interfaces:**
- Consumes: Task 1 & 2 IOCTLs (`IOCTL_DSORCA_SET_ASIO_CLIENT_INFO`, `IOCTL_DSORCA_SET_SAFE_MODE`, `IOCTL_DSORCA_GET_DEVICE_INFO`).
- Produces:
  - Shared IPC constants (in `asio/control_panel.h` or `shared/dsorca_panel_ipc.h`):
    - `DSORCA_PANEL_WND_CLASS` = `L"DsOrcaControlPanelWndClass"`
    - `DSORCA_PANEL_REG_PATH` = `L"Software\\DS-ORCA-MK3"` (`PanelPath` under `HKLM`)
    - `DSORCA_ASIO_REG_PATH` = `L"Software\\DS-ORCA-MK3\\ASIO"` (`BufferSamples`, `SafeMode`, `ConfigGeneration` under `HKCU`)
    - `DSORCA_CONFIG_CHANGED_EVENT` = `L"Local\\DsOrcaAsioConfigChangedEvent"`
    - `DSORCA_WM_SHOW_PANEL_MSG` = `L"DsOrcaShowControlPanelMsg"` (`RegisterWindowMessageW`, `wParam` = tab index `0..4`)

- [ ] **Step 1: Add failing unit tests in `tests/asio_host_test.cpp`**

Add tests in `RunUnitTests()` verifying:
1. `SafeMode` (`0`/`1`) and `ConfigGeneration` registry helpers (`HKCU\Software\DS-ORCA-MK3\ASIO`).
2. `createBuffers()` buffer-size writeback helper does **not** increment `ConfigGeneration` or pulse `Local\DsOrcaAsioConfigChangedEvent` (Review Focus #3).
3. `ResolveInstalledPanelPath()` uses `KEY_WOW64_64KEY` and works identically on both x64 and x86 WOW64 builds (Review Focus #4).
4. `IASIO::controlPanel()` falls back cleanly to the embedded modal dialog when no external `ds_orca_panel.exe` is installed.

- [ ] **Step 2: Build and run `asio_host_test64 --unit` to verify failure**

Run: `cmd /c "asio\build_asio.cmd && build\asio_host_test64.exe --unit --dll build\x64\Release\ds_orca_asio64.dll"`
Expected: FAIL compiling/running new assertions.

- [ ] **Step 3: Implement ASIO DLL client info, Safe Mode sync, Option B writeback, config watcher & panel handoff**

Create `shared/dsorca_panel_ipc.h` with the shared window class, registry key/value names, tab indices (`DSORCA_TAB_STATUS = 0` .. `DSORCA_TAB_ABOUT = 4`), and event name.
In `asio/control_panel.{h,cpp}`: add `DsOrcaLoadSafeModeFromRegistry()`, `DsOrcaSaveSafeModeToRegistry(bool)`, `DsOrcaLoadConfigGeneration()`, `DsOrcaNotifyExternalConfigChanged()`, and `DsOrcaResolveInstalledPanelPath(wchar_t* outBuf, size_t cch)` (using `KEY_READ | KEY_WOW64_64KEY` on `HKLM\Software\DS-ORCA-MK3`).
In `asio/ds_orca_asio.cpp`:
- On `init()`: extract executable basename via `GetModuleFileNameW(NULL, ...)`, send `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO`, push saved `SafeMode` via `IOCTL_DSORCA_SET_SAFE_MODE`, record baseline `ConfigGeneration`, and start a lightweight non-RT config-watcher thread waiting on `Local\DsOrcaAsioConfigChangedEvent` + stop event (when `ConfigGeneration` advances, invoke `m_callbacks->asioMessage(kAsioResetRequest, 0, nullptr, nullptr)` off-lock).
- Keep `getBufferSize()` returning `minSize = 64, maxSize = 2048, preferredSize = reg, granularity = -1` (Option B).
- On `createBuffers(..., bufferSize, ...)`: persist `bufferSize` to `HKCU\...\BufferSamples` directly **without** incrementing `ConfigGeneration` or signaling the event.
- On `controlPanel()`: if `FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr)` exists, `PostMessageW(hwnd, RegisterWindowMessageW(DSORCA_WM_SHOW_PANEL_MSG), DSORCA_TAB_BUFFER, 0)` and return `ASE_OK`; else if `DsOrcaResolveInstalledPanelPath` finds `ds_orca_panel.exe` on disk, launch `"<path>" --tab buffer` via `CreateProcessW` and return `ASE_OK`; else fall back to `DsOrcaShowControlPanel`.

- [ ] **Step 4: Build dual-arch ASIO DLLs and run x64 + x86 unit tests**

Run:
```cmd
cmd /c "asio\build_asio.cmd"
build\asio_host_test64.exe --unit --dll build\x64\Release\ds_orca_asio64.dll
build\asio_host_test32.exe --unit --dll build\Win32\Release\ds_orca_asio32.dll
```
Expected: 0 warnings and `PASS` on both x64 and x86.

- [ ] **Step 5: Commit**

```bash
git add shared/dsorca_panel_ipc.h asio/control_panel.h asio/control_panel.cpp asio/ds_orca_asio.cpp tests/asio_host_test.cpp
git commit -m "feat(asio): report host DAW info, sync buffer size/safe mode, and hand off controlPanel to tray utility"
```

---

### Task 4: Native Win32 System-Tray Control Panel (`panel/` + `LICENSE`)

**Files:**
- Create: `LICENSE`
- Create: `panel/resource.h`
- Create: `panel/panel_backend.h`, `panel/panel_backend.cpp`
- Create: `panel/volume_endpoint.h`, `panel/volume_endpoint.cpp`
- Create: `panel/panel_ui.h`, `panel/panel_ui.cpp`, `panel/panel_ui.rc`, `panel/panel_ui.manifest`
- Create: `panel/ds_orca_panel.cpp`
- Create: `panel/build_panel.cmd`

**Interfaces:**
- Consumes: `shared/dsorca_ioctl.h` (`GUID_DEVINTERFACE_DSORCA_CONTROL`, `\ctrl` IOCTLs), `shared/dsorca_panel_ipc.h`.
- Produces: `build\x64\Release\ds_orca_panel.exe` supporting `--minimized`, `--tab <status|buffer|volume|info|about>`, `--exit`, `--self-test`.

- [ ] **Step 1: Create `LICENSE` (MIT) and scaffold `panel/panel_backend.{h,cpp}` + `--self-test` harness**

Write `LICENSE` (standard MIT license for the open-source DS-ORCA MK3 driver project).
Write `panel/panel_backend.h` with pure, unit-testable functions:
- `DsOrcaFormatTrayTooltip(const DsOrcaPanelSnapshot& snap, wchar_t* out, size_t cch)` — verifies `<= 127` chars, Focusrite-style `"DS-ORCA MK3 - 48000 Hz (256 smp) - ASIO: ProTools.exe"`, connected idle `"DS-ORCA MK3 - 48000 Hz - Ready"`, and `"DS-ORCA MK3 - Disconnected"`.
- `DsOrcaFormatLatencyText(uint32_t samples, uint32_t sampleRate, wchar_t* out, size_t cch)` — handles `sampleRate == 0` cleanly (`"N/A"`, Review Focus #5) and formats `"544 samples (11.33 ms)"`.
- `DsOrcaFormatBcdRevision(uint16_t bcdDevice, wchar_t* out, size_t cch)` — `0x0104` -> `"v1.04"`.
- `DsOrcaParsePanelCli(int argc, wchar_t** argv, DsOrcaPanelCliOptions* out)` — parses `--minimized`, `--tab <name>`, `--exit`, `--self-test`.
Write failing `--self-test` assertions in `panel/ds_orca_panel.cpp` covering all 4 helpers + disconnected snapshot safety.

- [ ] **Step 2: Build and run `--self-test` to verify failure (RED)**

Run: `cmd /c "panel\build_panel.cmd && build\x64\Release\ds_orca_panel.exe --self-test"`
Expected: FAIL before implementing `panel_backend.cpp`.

- [ ] **Step 3: Implement `panel_backend.cpp`, `volume_endpoint.{h,cpp}`, `panel_ui.{h,cpp,rc,manifest}`, and `ds_orca_panel.cpp`**

- `panel/panel_backend.cpp`: `\ctrl` discovery via `SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DSORCA_CONTROL, ...)`, `CreateFileW` (`GENERIC_READ | GENERIC_WRITE`, `FILE_SHARE_READ | FILE_SHARE_WRITE`), `QuerySnapshot()` (`GET_CAPS` + `GET_STATUS` + `GET_DEVICE_INFO`), `ApplyBufferSize(uint32_t)` & `ApplySafeMode(bool)` (writes `HKCU\Software\DS-ORCA-MK3\ASIO`, bumps `ConfigGeneration`, calls `IOCTL_DSORCA_SET_SAFE_MODE`, signals `Local\DsOrcaAsioConfigChangedEvent`), `ResetXruns()`.
- `panel/volume_endpoint.{h,cpp}`: `IMMDeviceEnumerator` + `IMMNotificationClient` + `IAudioEndpointVolume` + `IAudioEndpointVolumeCallback` matching active `DS-ORCA MK3` Render (`Speakers`, Master + L/R + Mute) and Capture (`Line`, Master + Mute) endpoints, posting a custom WM notification to the UI thread when external Windows volume changes occur, and releasing all COM references safely on disconnect/exit.
- `panel/panel_ui.{h,cpp,rc,manifest}`:
  - Common Controls v6 manifest + `SetProcessDPIAware()`.
  - 5-tab `SysTabControl32` (`Status`, `Buffer Settings`, `Volume`, `Info`, `About`) matching the Thesycon reference layout:
    - **Status:** Device state, sample rate, active ASIO client (`Active — ProTools.exe (64-bit, PID ...)` / `Open (Idle)` / `ASIO not active`), WDM playback/capture active state, USB xrun count + `Reset` button.
    - **Buffer Settings:** `Preferred ASIO Buffer Size` dropdown (`64..2048`), `Safe Mode` checkbox (instant apply), `ASIO Status` box (`Current Sample Rate`, `Input Latency`, `Output Latency`, active DAW line).
    - **Volume:** Output `Speakers` (Master + L + R + Mute) and Input `Line` (Master + Mute).
    - **Info:** `Device Info` 2-column table (`Manufacturer`, `Product`, `VID/PID`, `Revision`, `Serial No`).
    - **About:** `Driver Info` (`Version 1.1.0`, `Release Build — Windows 8.1 / 10 / 11`), explicit **MIT License** open-source disclosure, clickable `SysLink` to `https://github.com/momochisoundpost/ds-orca-mk3-driver`, and clean GDI-drawn `< ASIO > COMPATIBLE` badge with *"ASIO is a registered trademark of Steinberg Media Technologies GmbH"*.
  - Programmatic multi-size icon (tray + titlebar) with connected/active/disconnected visual distinction.
- `panel/ds_orca_panel.cpp`: Single-instance mutex (`Local\DsOrcaControlPanelSingleInstanceMutex`), `--exit` sends `WM_CLOSE` with exit-flag / custom `WM_DSORCA_EXIT_PANEL` to running instance and waits up to 3s for clean exit, `Shell_NotifyIconW` tray icon with Focusrite-style tooltip & right-click menu (`Open Control Panel`, `Preferred Buffer Size ▸`, `Safe Mode`, `About...`, `Exit`), `[X]` hides to tray, `250 ms` visible / `1000 ms` hidden polling, and `RegisterDeviceNotificationW` (`DBT_DEVTYP_DEVICEINTERFACE` + `DBT_DEVTYP_HANDLE`) closing `\ctrl` immediately on `DBT_DEVICEQUERYREMOVE` / remove (Review Focus #2).

- [ ] **Step 4: Build `ds_orca_panel.exe`, audit Win 8.1 PE headers/imports, and run `--self-test` (GREEN)**

Run:
```cmd
cmd /c "panel\build_panel.cmd"
build\x64\Release\ds_orca_panel.exe --self-test
cmd /c "call scripts\toolchain_env.cmd x64 && dumpbin /headers build\x64\Release\ds_orca_panel.exe | findstr /i \"subsystem operating\""
cmd /c "call scripts\toolchain_env.cmd x64 && dumpbin /imports build\x64\Release\ds_orca_panel.exe | findstr /i \".dll\""
```
Expected: 0 warnings, `PASS` (`exit 0`), `6.03` subsystem/OS version, standard Win8.1-safe DLL imports only (`KERNEL32`, `USER32`, `GDI32`, `COMCTL32`, `SHELL32`, `ADVAPI32`, `OLE32`, `SETUPAPI`).

- [ ] **Step 5: Commit**

```bash
git add LICENSE panel/
git commit -m "feat(panel): add native Win32 5-tab system-tray control panel with DAW tooltip, Core Audio volume, and MIT about tab"
```

---

### Task 5: Offline Packaging, Installer/Uninstaller Integration, VM Harness Update & Verification

**Files:**
- Modify: `scripts/build_dist.ps1:200-334`
- Modify: `pkg/install.bat`
- Modify: `pkg/uninstall.bat`
- Modify: `tests/vm_verify.ps1`
- Modify: `README.md`

**Interfaces:**
- Consumes: `build\x64\Release\ds_orca_panel.exe` from Task 4 + updated `ds_orca_uac2.sys` & `ds_orca_asio*.dll` from Tasks 2–3.
- Produces: 9-file SHA-256 test-signed offline bundle in `dist/ds-orca-mk3-driver/`.

- [ ] **Step 1: Integrate `ds_orca_panel.exe` into `scripts/build_dist.ps1`**

Invoke `panel\build_panel.cmd`, run `build\x64\Release\ds_orca_panel.exe --self-test`, copy `ds_orca_panel.exe` into `dist\ds-orca-mk3-driver\`, SHA-256 test-sign and verify its Authenticode chain against `ds_orca_test_root.cer`, and update expected deliverables count from 8 to 9.

- [ ] **Step 2: Update `pkg/install.bat` and `pkg/uninstall.bat`**

- `pkg/install.bat`:
  - Stop any running `ds_orca_panel.exe` (`--exit`, fallback `taskkill /f /im ds_orca_panel.exe >nul 2>&1`) before driver/file updates.
  - Copy `ds_orca_panel.exe` to `%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe`.
  - Write `HKLM\Software\DS-ORCA-MK3` `PanelPath` (via `%SYS64%\reg.exe`) and `HKLM\Software\Microsoft\Windows\CurrentVersion\Run` `"DS-ORCA MK3 Control Panel"` = `"\"%ProgramFiles%\\DS-ORCA MK3\\ds_orca_panel.exe\" --minimized"`.
  - Launch `start "" "%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe" --minimized` unless `--no-launch` is passed.
- `pkg/uninstall.bat`:
  - Stop `ds_orca_panel.exe` (`--exit` + `taskkill` fallback) **before** `pnputil -f -d` (Review Focus #2).
  - Delete `HKLM\Software\Microsoft\Windows\CurrentVersion\Run` `"DS-ORCA MK3 Control Panel"`, `HKLM\Software\DS-ORCA-MK3`, and `%ProgramFiles%\DS-ORCA MK3`.

- [ ] **Step 3: Update `tests/vm_verify.ps1` and `README.md`**

In `tests/vm_verify.ps1`: stage `ds_orca_panel.exe`, verify `ds_orca_panel.exe --self-test` in VM, confirm `install.bat` installs `%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe` and autostart registry entry, verify `uninstall.bat` stops `ds_orca_panel.exe` and cleans up `%ProgramFiles%\DS-ORCA MK3` cleanly. Keep PowerShell 4.0 syntax clean (`ParseFile` = 0 errors).
Update `README.md` with the new tray control panel features and MIT license section.

- [ ] **Step 4: Run full offline build, signing, PE audit, non-admin batch guards, and unit test suite**

Run:
```powershell
powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1
python tools\uac2_probe.py --self-test
python tools\check_win81_imports.py --self-test
```
Also verify `[System.Management.Automation.Language.Parser]::ParseFile` on `tests\vm_verify.ps1` = `0` errors, non-admin `pkg\install.bat` and `pkg\uninstall.bat` exit `1`, and `Cert:\CurrentUser\My` / `LocalMachine` contain `0` `DS-ORCA` test certs on the build host.
Expected: `=== BUILD & PACKAGING SUCCEEDED ===` (9/9 deliverables), all tests PASS, 0 warnings.

- [ ] **Step 5: Commit**

```bash
git add scripts/build_dist.ps1 pkg/install.bat pkg/uninstall.bat tests/vm_verify.ps1 README.md
git commit -m "build(pkg): bundle signed ds_orca_panel.exe with installer autostart and clean uninstall"
```

---

## Self-Review Results

- **Spec coverage:** Every section of `docs/superpowers/specs/2026-11-29-ds-orca-tray-panel-design.md` maps to a concrete task — §5.1 ABI (Task 1), §5.2 Kernel `\ctrl`/descriptors/DAW tracking/Safe Mode/`CAP_VOLUME` (Task 2), §5.3 ASIO DLL Option B writeback/watcher/panel handoff (Task 3), §5.4 5-tab Win32 tray panel + Core Audio volume + MIT About tab (Task 4), §5.5 Packaging/Installer/Uninstaller/Verification (Task 5).
- **Step scan:** Every step specifies exact files, symbols, commands, and expected outputs without transcribing full implementation bodies.
- **Type consistency:** Checked `GUID_DEVINTERFACE_DSORCA_CONTROL`, `DSORCA_DEVICE_INFO` (`552` bytes), `DSORCA_SAFE_MODE_REQ` (`4` bytes), `DSORCA_ASIO_CLIENT_INFO_REQ` (`136` bytes), `DSORCA_PANEL_WND_CLASS`, `DSORCA_CONFIG_CHANGED_EVENT`, and `DSORCA_WM_SHOW_PANEL_MSG` across all 5 tasks.
- **Review Focus:** All 5 failure modes (`TerminateProcess` client cleanup, PnP/uninstall handle contention, Option B writeback loop prevention, WOW64 `KEY_WOW64_64KEY` registry lookup, and disconnected/zero-rate UI safety) are explicitly pinned to tasks and tests.
