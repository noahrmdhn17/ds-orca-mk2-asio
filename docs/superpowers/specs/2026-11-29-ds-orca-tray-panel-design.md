# DS-ORCA MK3 System-Tray Control Panel Design Specification

**Date:** 2026-11-29  
**Target Hardware:** Dolphin Sound DS-ORCA MK3 (`USB\VID_0D8C&PID_0270&REV_0104`)  
**Target OS:** Windows 8.1, Windows 10, Windows 11 (64-bit; WOW64 32-bit ASIO host compatible)  
**License:** MIT License  
**Status:** Approved

---

## 1. Intent & Motivation

Now that the native Windows 8.1/10/11 WDM/PortCls UAC2 kernel driver (`ds_orca_uac2.sys`) and dual-arch ASIO 2.3 COM DLLs (`ds_orca_asio64.dll`, `ds_orca_asio32.dll`) work reliably on bare-metal Windows 8.1, day-to-day studio use needs a dedicated desktop & system-tray control utility modeled after the **Thesycon TUSBAudio Control Panel** combined with **Focusrite-style active DAW awareness**.

Previously, driver settings were only accessible inside a DAW via `IASIO::controlPanel()`, and the kernel driver's `\asio` file object enforced single-handle exclusivity (`STATUS_DEVICE_BUSY`), preventing an external tray utility from querying live status while Pro Tools 12.5 or another DAW held ASIO open.

This project adds:
1. A non-exclusive `\ctrl` telemetry/configuration interface and real **Safe Mode** latency headroom in `ds_orca_uac2.sys`, plus active ASIO client process tracking.
2. A lightweight native Win32/C++ system-tray utility (`ds_orca_panel.exe`) with the classic 5-tab layout (`Status`, `Buffer Settings`, `Volume`, `Info`, `About`), dynamic tray tooltip showing the active DAW, quick-switch tray context menu, Windows Core Audio volume synchronization, and an open-source MIT license disclosure.
3. Seamless `IASIO::controlPanel()` handoff so clicking **Setup → Hardware** in Pro Tools 12.5 opens and focuses this same utility.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Always-available Tray Utility:** Runs quietly in the Windows notification area at login (`--minimized`), using `< 4 MB` RAM and zero polling CPU spikes when hidden in the tray.
- **Live Telemetry Alongside Active DAWs:** Queries live sample rate, streaming status, WDM/ASIO activity, xrun count, latencies, and USB descriptor strings even while Pro Tools 12.5 holds the exclusive `\asio` handle.
- **Focusrite-Style DAW Identification:** Displays the active ASIO host process name (e.g., `ProTools.exe`) and PID in both the tray icon tooltip, tray right-click menu header, `Status` tab, and `Buffer Settings` tab, clearing automatically even if the DAW crashes (`IRP_MJ_CLEANUP`).
- **Live Buffer Size & Real Safe Mode:** Changing **Preferred ASIO Buffer Size** (`64..2048` samples) or **Safe Mode** immediately persists to registry, updates the kernel driver, and notifies any open ASIO DAW via `kAsioResetRequest`.
- **Hardware-Backed Volume Tab:** Controls and reflects `Speakers` (`FU 0x09`) and `Line` (`FU 0x0B`) volume and mute in real time via Windows Core Audio (`IAudioEndpointVolume` + `IAudioEndpointVolumeCallback`).
- **Authentic 5-Tab Layout & Open-Source Attribution:** Implements `Status`, `Buffer Settings`, `Volume`, `Info`, and `About` tabs with native Win32 Common Controls v6 visual styles, displaying an explicit **MIT License** open-source disclosure, clickable GitHub repository link, and compliant Steinberg ASIO trademark notice.
- **PnP & Uninstaller Hygiene:** Never blocks USB safe-removal or `uninstall.bat` (`RegisterDeviceNotificationW` closes `\ctrl` immediately on query-remove/remove, and reconnects automatically on arrival).

### Non-Goals
- Software DSP effects (EQ, compressor, virtual surround, software loopback matrix).
- Per-application Windows Audio Session (`IAudioSessionControl2`) mixer sliders — the `Volume` tab controls the DS-ORCA MK3 master `Speakers` and `Line` endpoints only.
- Sample-rate dropdown inside the control panel when no DAW is active — Windows Shared Mode rate continues to be governed by Windows Sound properties while ASIO owns hardware clock rate whenever a DAW is active (matching existing driver spec §7.1).

### Anti-Goals (Failure Conditions Even If Functional)
- **Blocking Pro Tools or causing real-time audio glitches:** Polling `\ctrl` or opening the GUI must never acquire spinlocks or contend with Pro Tools' real-time audio thread (`outputReady()` / `SwitchEvent`).
- **External runtime requirements:** Requiring `.NET`, WebView2, VC++ Redistributable DLLs, or internet access on an airgapped Windows 8.1 studio machine is unacceptable.
- **Steinberg trademark/copyright infringement:** Do not embed ripped third-party bitmap logos from commercial OEM installers; render clean original vector/GDI typography with the proper Steinberg trademark attribution text.
- **Locking driver uninstallation:** Leaving an open device handle that causes `pnputil -f -d` or Device Manager uninstall to demand a reboot.

---

## 3. Constraints

- **Windows 8.1 ABI (`0x0603`):**
  - `ds_orca_uac2.sys`: Pure WDM/PortCls (`_WIN32_WINNT=0x0603`, `NTDDI_WINBLUE`), verified by `tools/check_win81_imports.py`.
  - `ds_orca_panel.exe`: Native x64 C++17 Win32 GUI (`/SUBSYSTEM:WINDOWS,6.03`, static CRT `/MT`, Common Controls v6 manifest, system DPI-aware via `SetProcessDPIAware()`), compiled with the repo's portable `.tools\toolchain\`.
- **Backwards-Compatible ASIO Interface:** Existing `GUID_DEVINTERFACE_DSORCA_ASIO` (`\asio`) remains strictly single-entry and single-owner so existing 64-bit and 32-bit ASIO hosts continue enumerating index `0` without ambiguity.
- **Test-Signed Offline Deployment:** `ds_orca_panel.exe` is SHA-256 test-signed with the project root certificate in `scripts/build_dist.ps1` and deployed completely offline by `pkg/install.bat`.

---

## 4. Approaches Considered

### Approach 1 (Selected): Native Win32/C++ Tray App (`ds_orca_panel.exe`) + Non-Exclusive Kernel `\ctrl` Handle
- **Summary:** Add a dedicated `GUID_DEVINTERFACE_DSORCA_CONTROL` (`\ctrl`) non-exclusive handle to `ds_orca_uac2.sys` for read/control IOCTLs (`GET_CAPS`, `GET_STATUS`, `GET_DEVICE_INFO`, `SET_SAFE_MODE`, `RESET_XRUNS`), add `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO` on `\asio` so the ASIO DLL reports the host process name, and build `ds_orca_panel.exe` in pure Win32/C++ (`ComCtl32` tabs + `Shell_NotifyIconW` + `IAudioEndpointVolume`).
- **Pros:** Zero `STATUS_DEVICE_BUSY` races with DAWs; real kernel Safe Mode; `< 250 KB` static binary; `< 4 MB` RAM; authentic Thesycon native Win32 look; zero external runtimes on airgapped Windows 8.1.
- **Cons:** Requires a small, surgical update and rebuild of `ds_orca_uac2.sys`.

### Approach 2 (Rejected): Pure User-Mode Tray App via ASIO DLL IPC Proxy
- **Summary:** Keep `ds_orca_uac2.sys` unchanged; poll `\asio` only when idle and proxy telemetry over a user-mode named pipe from `ds_orca_asio*.dll` when a DAW is open.
- **Why rejected:** Introduces a handle-open race where tray polling can cause a launching DAW's `CreateFileW("\\asio")` to fail with `STATUS_DEVICE_BUSY`, cannot implement kernel Safe Mode buffering, and complicates USB descriptor retrieval.

### Approach 3 (Rejected): C# / WPF Tray App + Kernel `\ctrl` Handle
- **Summary:** Same kernel `\ctrl` design with a `.NET Framework 4.5.1` WPF UI.
- **Why rejected:** Requires provisioning an additional C#/.NET build toolchain, adds ~40–60 MB working-set overhead for a background tray icon, and diverges from the crisp native Win32 Thesycon aesthetic.

---

## 5. Detailed Design

### 5.1 Shared ABI Additions (`shared/dsorca_ioctl.h`)

1. **Control Device Interface GUID & Reference String:**
   - `GUID_DEVINTERFACE_DSORCA_CONTROL`: `{8E6F4A23-5C19-4D7B-9E42-1F7A38C4D502}`
   - `DSORCA_CTRL_REF_STRING`: `L"ctrl"` (`DSORCA_CTRL_DEVICE_SUFFIX`: `L"\\ctrl"`)
   - Separate from `GUID_DEVINTERFACE_DSORCA_ASIO` so `SetupDiEnumDeviceInterfaces(..., &GUID_DEVINTERFACE_DSORCA_ASIO, 0, ...)` always yields `\asio` only.

2. **New IOCTLs (`METHOD_BUFFERED`, fixed-width WOW64-safe structs with compile-time size assertions):**
   - `IOCTL_DSORCA_GET_DEVICE_INFO` (`0x807`, valid on `\ctrl` and `\asio`, `FILE_ANY_ACCESS`):
     ```c
     typedef struct _DSORCA_DEVICE_INFO {
         uint16_t vendor_id;            /* 0x0D8C */
         uint16_t product_id;           /* 0x0270 */
         uint16_t bcd_device;           /* 0x0104 -> v1.04 */
         uint16_t usb_speed_high;       /* 1 = High-Speed */
         uint32_t driver_version_packed; /* e.g. 0x00010100 -> 1.1.0 */
         uint32_t safe_mode_enabled;    /* 0 or 1 */
         uint32_t asio_client_open;     /* 0 or 1 */
         uint32_t asio_streaming;       /* 0 or 1 */
         uint32_t asio_client_pid;      /* Owning DAW PID or 0 */
         uint32_t asio_client_bits;     /* 64, 32, or 0 */
         uint32_t wavert_render_active; /* 0 or 1 */
         uint32_t wavert_capture_active;/* 0 or 1 */
         wchar_t  manufacturer[64];     /* USB iManufacturer or "Dolphin Sound" */
         wchar_t  product[64];          /* USB iProduct or "DS-ORCA MK3" */
         wchar_t  serial_number[64];    /* USB iSerialNumber or L"" */
         wchar_t  asio_client_name[64]; /* e.g. L"ProTools.exe" or L"" */
     } DSORCA_DEVICE_INFO;              /* 552 bytes exact */
     ```
   - `IOCTL_DSORCA_SET_SAFE_MODE` (`0x808`, valid on `\ctrl` and `\asio`, `FILE_ANY_ACCESS`):
     - Input: `DSORCA_SAFE_MODE_REQ { uint32_t safe_mode_enabled; }` (`4` bytes).
   - `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO` (`0x809`, valid **only** on owning `\asio` handle):
     - Input: `DSORCA_ASIO_CLIENT_INFO_REQ { uint32_t client_pid; uint32_t client_bits; wchar_t client_name[64]; }` (`136` bytes). Enforces null-termination in kernel.
   - `IOCTL_DSORCA_RESET_XRUNS` (`0x80A`, valid on `\ctrl` and `\asio`):
     - Zeroes `UsbEngine.XrunCount` via `InterlockedExchange`.

*(Note: Existing `IOCTL_DSORCA_GET_CAPS` `0x800` and `IOCTL_DSORCA_GET_STATUS` `0x806` remain binary-identical so existing tests and binaries never break, and are also permitted on `\ctrl` handles.)*

### 5.2 Kernel Driver Updates (`driver/`)

1. **Non-Exclusive `\ctrl` FileObject Routing (`adapter.cpp`, `asio_iface.cpp`, `driver.h`):**
   - Register `GUID_DEVINTERFACE_DSORCA_CONTROL` with reference string `L"ctrl"` (`DevExt->CtrlInterfaceSymLink`) alongside `AsioInterfaceSymLink` in `DsOrcaStartDevice`, enabling/disabling both together on PnP Stop/SurpriseRemoval/Remove.
   - Tag `\ctrl` opens with `fileObj->FsContext = (PVOID)(ULONG_PTR)DSORCA_CTRL_FILE_MAGIC` and `fileObj->FsContext2 = devExt` (`DsOrcaDevExtAddRef`). Track `volatile LONG CtrlOpenCount` on `DevExt` for diagnostics only — multiple simultaneous `\ctrl` opens are allowed.
   - On `\ctrl` `DEVICE_CONTROL`, allow **only** `GET_CAPS`, `GET_STATUS`, `GET_DEVICE_INFO`, `SET_SAFE_MODE`, and `RESET_XRUNS`; reject streaming-mutation IOCTLs (`SET_SAMPLE_RATE`, `PREPARE_BUFFERS`, `START`, `STOP`, `RELEASE_BUFFERS`, `SET_ASIO_CLIENT_INFO`) with `STATUS_ACCESS_DENIED`.

2. **Cached USB Device & String Descriptors (`usb_uac2.c`, `driver.h`):**
   - During `DsOrcaUsbInit` (`PASSIVE_LEVEL`), query the 18-byte `USB_DEVICE_DESCRIPTOR` via `URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE` to cache `idVendor`, `idProduct`, `bcdDevice`, and string indices (`iManufacturer`, `iProduct`, `iSerialNumber`).
   - Query `LANGID` (`0x0409` preferred, fallback first supported language) and fetch non-zero `USB_STRING_DESCRIPTOR`s into null-terminated `WCHAR[64]` buffers on `DSORCA_USB_ENGINE`. If a string descriptor is `0` or fails, fall back cleanly (`Manufacturer = L"Dolphin Sound"`, `Product = L"DS-ORCA MK3"`, `SerialNumber = L""`). Zero USB descriptor traffic occurs during runtime IOCTL polling.

3. **Active ASIO Client Tracking (`asio_iface.cpp`):**
   - On `DsOrcaAsioHandleCreate`, record `ClientPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId()`, `ClientBits = IoIs32bitProcess(Irp) ? 32u : 64u`, and default `ClientName = L"ASIO Host"` under `AsioSlot.Mutex`.
   - When the ASIO DLL immediately sends `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO`, copy the sanitized executable basename (e.g., `L"ProTools.exe"`) into `AsioSlot.ClientName`.
   - On `DsOrcaAsioResetSlotLocked` (`IRP_MJ_CLEANUP` / crash / close), zero `ClientPid`, `ClientBits`, and `ClientName` so crashed DAWs disappear from status immediately.

4. **Real Kernel Safe Mode (`usb_isoch.c`, `wavert.cpp`, `asio_iface.cpp`):**
   - Add `volatile LONG SafeModeEnabled` (default `0`) on `DSORCA_USB_ENGINE`.
   - When `SafeModeEnabled == 1`:
     - Increase the URB ring active depth / ASIO latency reporting margin: `DSORCA_URB_RING_DEPTH` widens its maximum static array capacity from `6` to `10` (`DSORCA_URB_RING_MAX_DEPTH = 10`, submitting `6` URBs in normal mode and `10` URBs in Safe Mode when starting isoch streaming, adding `+4 ms` of USB host controller schedule cushion against DPC/CPU stalls).
     - `IOCTL_DSORCA_GET_CAPS` adds the extra `+4 ms` (`(rate * 4 + 999) / 1000` samples) to `output_latency_samples` (and `input_latency_samples`) when `SafeModeEnabled == 1`, so DAW delay compensation stays sample-accurate.
     - Changing `SafeModeEnabled` via `IOCTL_DSORCA_SET_SAFE_MODE` updates `SafeModeEnabled` immediately; if the USB isoch engine is active without ASIO streaming it applies on next stream start, and if ASIO is open the tray app triggers `Local\DsOrcaAsioConfigChangedEvent` so the DAW issues an ASIO reset and restarts streaming with the new depth.

### 5.3 ASIO COM DLL Updates (`asio/ds_orca_asio.cpp`, `asio/control_panel.*`)

1. **Report Host Process Info, Sync Buffer Size & Apply Saved Safe Mode:**
   - In `CDsOrcaAsio::init()`, query `GetModuleFileNameW(NULL, ...)` to extract the host `.exe` filename (e.g. `ProTools.exe`), send `IOCTL_DSORCA_SET_ASIO_CLIENT_INFO`, and read `SafeMode` (`REG_DWORD`, default `0`) from `HKCU\Software\DS-ORCA-MK3\ASIO` to push `IOCTL_DSORCA_SET_SAFE_MODE` so Safe Mode applies even if the tray utility was closed.
   - Keep `CDsOrcaAsio::getBufferSize()` advertising `minSize = 64`, `maxSize = 2048`, `preferredSize = reg`, `granularity = -1` so Pro Tools 12.5's *Playback Engine → H/W Buffer Size* dropdown stays unlocked.
   - In `CDsOrcaAsio::createBuffers(..., bufferSize, ...)`, write `bufferSize` back to `HKCU\Software\DS-ORCA-MK3\ASIO\BufferSamples` (without triggering `kAsioResetRequest`) so the tray tooltip and `Buffer Settings` tab stay in sync whenever Pro Tools switches buffer size. Changing `BufferSamples` or `SafeMode` from the tray/panel still updates `HKCU` and emits `kAsioResetRequest` for DAWs that adopt `preferredSize`.
2. **Live External Reset Notification (`Local\DsOrcaAsioConfigChangedEvent`):**
   - Create/open a manual-reset or auto-reset Win32 named event `Local\DsOrcaAsioConfigChangedEvent` (or poll a lightweight `HKCU` sequence counter / named event inside a non-RT background watcher thread while initialized). Because multiple processes or rapid toggles may occur, use a small shared sequence number or named manual-reset event + registry re-read: when `ds_orca_panel.exe` changes `BufferSamples` or `SafeMode`, the watcher thread in the active `CDsOrcaAsio` instance detects the change and calls `m_callbacks->asioMessage(kAsioResetRequest, 0, nullptr, nullptr)` outside `m_cs` and off the real-time thread.
3. **`IASIO::controlPanel()` Handoff:**
   - First check `FindWindowW(L"DsOrcaControlPanelWndClass", nullptr)`: if running, send `PostMessageW(hwnd, WM_DSORCA_SHOW_PANEL, TAB_BUFFER_SETTINGS, 0)` and return `ASE_OK` immediately (non-blocking for the DAW!).
   - Otherwise resolve `ds_orca_panel.exe` from `HKLM\Software\DS-ORCA-MK3` (`PanelPath`, checking `KEY_WOW64_64KEY` from 32-bit WOW64 hosts) and spawn `"ds_orca_panel.exe" --tab buffer` via `CreateProcessW`.
   - Only if `ds_orca_panel.exe` is not present on disk (e.g., standalone `asio_host_test.exe --unit` runs), fall back to the embedded modal `DsOrcaShowControlPanel` dialog.

### 5.4 System-Tray Control Panel Application (`panel/`)

New directory `panel/`:
- `panel/ds_orca_panel.cpp` — Entry point (`wWinMain`), single-instance mutex (`Local\DsOrcaControlPanelSingleInstanceMutex`), CLI parser (`--minimized`, `--tab <status|buffer|volume|info|about>`, `--exit`, `--self-test`), hidden/main window loop, PnP `WM_DEVICECHANGE` handler, and tray icon (`Shell_NotifyIconW`).
- `panel/panel_backend.{h,cpp}` — Clean testable backend separating `\ctrl` IOCTL queries, registry persistence (`HKCU\Software\DS-ORCA-MK3\ASIO`), tooltip string formatting, and latency millisecond math from Win32 HWNDs.
- `panel/volume_endpoint.{h,cpp}` — Windows Core Audio `IMMDeviceEnumerator` + `IMMNotificationClient` + `IAudioEndpointVolume` + `IAudioEndpointVolumeCallback` binding for DS-ORCA MK3 `Speakers` and `Line` endpoints.
- `panel/panel_ui.{h,cpp,rc,manifest}` & `panel/resource.h` — Native Win32 main frame (`DsOrcaControlPanelWndClass`) + `SysTabControl32` hosting 5 child tab pages, Common Controls v6 manifest, and custom GDI-rendered / `.ico` multi-size tray/window icon.
- `panel/build_panel.cmd` — Standalone portable toolchain build script producing `build\x64\Release\ds_orca_panel.exe` (`/W4 /WX /MT /SUBSYSTEM:WINDOWS,6.03`).

#### UI Layout & Behavior (Modeling Thesycon + Focusrite)

```text
+-----------------------------------------------------------------------+
| [Icon] Dolphin Sound DS-ORCA MK3 USB Audio Device Control Panel   [X] |
+-----------------------------------------------------------------------+
| [ Status ] [ Buffer Settings ] [ Volume ] [ Info ] [ About ]          |
| +-------------------------------------------------------------------+ |
| |  (Active tab page content — see per-tab breakdown below)          | |
| +-------------------------------------------------------------------+ |
+-----------------------------------------------------------------------+
```

1. **Window & Polling Lifecycle:**
   - Closing (`[X]` or `Esc`) hides the window to the system tray (`ShowWindow(SW_HIDE)`); choosing **Exit** from the tray menu (or running `ds_orca_panel.exe --exit` from `uninstall.bat`) destroys the window, removes the tray icon, closes `\ctrl`, and exits `0`.
   - Polling cadence:
     - When window is **visible**: `250 ms` timer queries `GET_STATUS` + `GET_DEVICE_INFO` (updates labels only when values change to prevent flicker).
     - When hidden in **tray**: `1000 ms` timer updates the tray tooltip/icon state when active DAW or sample rate changes (near-zero CPU).
   - PnP awareness: Registers `RegisterDeviceNotificationW` for both `GUID_DEVINTERFACE_DSORCA_CONTROL` (`DBT_DEVTYP_DEVICEINTERFACE`) and the open `\ctrl` `HANDLE` (`DBT_DEVTYP_HANDLE`). Immediately closes `\ctrl` on `DBT_DEVICEQUERYREMOVE` / `DBT_DEVICEREMOVEPENDING` / `DBT_DEVICEREMOVECOMPLETE` so PnP removal/uninstall never blocks, and re-opens on `DBT_DEVICEARRIVAL`.

2. **Tab 1 — `Status`:**
   - **USB Audio Device** group:
     - `Device State:` `Connected (USB 2.0 High-Speed)` or `No Device Connected`
     - `Current Sample Rate:` `48000 Hz` (or `N/A` when disconnected)
   - **Client Streaming Status** group:
     - `ASIO Status:` `Active — ProTools.exe (64-bit, PID 4120)` | `Open (Idle) — ProTools.exe` | `ASIO not active`
     - `Windows Audio (WDM):` `Playback & Capture Active` | `Playback Active` | `Capture Active` | `Idle`
     - `USB Xruns:` `<count>` + `[ Reset ]` button (`IOCTL_DSORCA_RESET_XRUNS`).

3. **Tab 2 — `Buffer Settings` (Matches Reference Screenshot 3):**
   - **Preferred ASIO Buffer Size** group:
     - `ComboBox`: `64 samples`, `128 samples`, `256 samples`, `512 samples`, `1024 samples`, `2048 samples`.
     - `CheckBox`: `[x] Safe Mode`
     - Selecting a new buffer size or toggling Safe Mode applies immediately (writes `HKCU\Software\DS-ORCA-MK3\ASIO`, calls `IOCTL_DSORCA_SET_SAFE_MODE`, signals active DAW to reset).
   - **ASIO Status** group:
     - `Current Sample Rate: 48000 Hz`
     - `Input Latency: 544 samples (11.33 ms)`
     - `Output Latency: 1568 samples (32.67 ms)`
     - `ASIO active (ProTools.exe)` or `ASIO not active`

4. **Tab 3 — `Volume`:**
   - **Output (`Speakers — DS-ORCA MK3`, `FU 0x09`)** group:
     - Master slider (`0%..100%` + dB readout), Left / Right channel sliders (matching `FU 0x09` per-channel hardware controls), and `[ ] Mute` checkbox bound to `IAudioEndpointVolume`.
   - **Input (`Line — DS-ORCA MK3`, `FU 0x0B`)** group:
     - Master slider (`0%..100%` + dB readout) and `[ ] Mute` checkbox bound to `IAudioEndpointVolume` (ganged stereo, matching `FU 0x0B` hardware's single Master register 1:1 with zero software DSP; `driver/topology.cpp` `CAP_VOLUME` `BASICSUPPORT` updated to match).
   - Registers `IAudioEndpointVolumeCallback` so changes made in Windows Sound / keyboard media keys reflect live in the sliders without feedback loops; disables controls cleanly when endpoints are absent.

5. **Tab 4 — `Info` (Matches Reference Screenshot 2):**
   - **Device Info** bordered grid/listview:
     - `Manufacturer:` `<USB iManufacturer>` (e.g., `Dolphin Sound` / hardware descriptor string)
     - `Product:` `<USB iProduct>` (e.g., `DS-ORCA MK3`)
     - `VID/PID:` `0x0D8C/0x0270`
     - `Revision:` `v1.04`
     - `Serial No:` `<USB iSerialNumber or N/A>`

6. **Tab 5 — `About` (Matches Reference Screenshot 1 + MIT Disclosure):**
   - **Driver Info** bordered list box:
     - `Driver Version 1.1.0 (x64 WDM / ASIO 2.3)`
     - `Release Build — Windows 8.1 / 10 / 11`
   - **Open-Source License Disclosure:**
     - *"Open-source driver and control panel for the Dolphin Sound DS-ORCA MK3. Released under the MIT License (free to use, modify, and distribute without warranty)."*
     - Clickable `SysLink` control: `https://github.com/momochisoundpost/ds-orca-mk3-driver` (opens via `ShellExecuteW` if clicked; safe offline).
   - **ASIO Compatibility Badge:**
     - Clean custom-drawn GDI badge (`< ASIO > COMPATIBLE`) with mandatory attribution subtitle: *"ASIO is a registered trademark of Steinberg Media Technologies GmbH"*.

7. **System Tray Icon & Right-Click Menu:**
   - **Dynamic Tooltip (`NOTIFYICONDATAW.szTip`):**
     - DAW active: `DS-ORCA MK3 - 48000 Hz (256 smp) - ASIO: ProTools.exe`
     - Connected, no DAW: `DS-ORCA MK3 - 48000 Hz - Ready`
     - Disconnected: `DS-ORCA MK3 - Disconnected`
   - **Right-Click Context Menu:**
     - `DS-ORCA MK3 — ASIO: ProTools.exe` *(disabled status header)*
     - `---`
     - **Open Control Panel** *(default bold item; also triggered on left-click / double-click)*
     - **Preferred Buffer Size ▸** (`64`, `128`, `256`, `512`, `1024`, `2048 samples` with radio bullet)
     - **Safe Mode** *(checked when enabled)*
     - `---`
     - **About...** *(opens window directly to About tab)*
     - **Exit**

### 5.5 Packaging, Installer & Verification (`pkg/`, `scripts/`, `tests/`)

- **`scripts/build_dist.ps1`:** Compiles `panel\build_panel.cmd`, runs `ds_orca_panel.exe --self-test` (headless verification of tooltip formatting, latency math, `bcdDevice` formatting, CLI parsing, and registry helpers), SHA-256 test-signs `ds_orca_panel.exe`, and stages it into `dist/ds-orca-mk3-driver/` (9 signed/verified deliverables total, plus `LICENSE` or MIT notice in README).
- **`pkg/install.bat`:**
  1. Invokes `"%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe" --exit` (plus `taskkill /f /im ds_orca_panel.exe >nul 2>&1` fallback) before updating the driver or files.
  2. Installs driver (`pnputil`) and ASIO DLLs (`System32` / `SysWOW64`) as before.
  3. Copies `ds_orca_panel.exe` to `%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe`.
  4. Writes `PanelPath` under `HKLM\Software\DS-ORCA-MK3` (64-bit view via `%SYS64%\reg.exe`) and registers autostart under `HKLM\Software\Microsoft\Windows\CurrentVersion\Run` (`DS-ORCA MK3 Control Panel` = `"\"%ProgramFiles%\\DS-ORCA MK3\\ds_orca_panel.exe\" --minimized"`).
  5. Launches `start "" "%ProgramFiles%\DS-ORCA MK3\ds_orca_panel.exe" --minimized` (unless `--no-launch` / `/silent` is passed by automated harnesses if needed).
- **`pkg/uninstall.bat`:**
  1. Cleanly stops `ds_orca_panel.exe` (`--exit` + `taskkill` fallback) **before** `pnputil -f -d` so no `\ctrl` handle is open.
  2. Removes the `Run` autostart value, `HKLM\Software\DS-ORCA-MK3` key, and `%ProgramFiles%\DS-ORCA MK3` directory.
  3. Unregisters both ASIO DLLs and removes the `oem*.inf` driver package.
- **Verification:**
  - `check_win81_imports.py` extended/run on `ds_orca_uac2.sys` (verifying any new descriptor URB helpers stay 100% Win 8.1 WDM clean) plus `dumpbin /headers /imports` check on `ds_orca_panel.exe` confirming `6.03` subsystem and zero Win10-only DLL imports.
  - Unit tests in `test_core`, `asio_host_test --unit` (verifying `IOCTL_DSORCA_DEVICE_INFO` struct sizes, `IASIO::controlPanel()` fallback/handoff, and live reset event), and `ds_orca_panel.exe --self-test`.
  - Live Windows 8.1 VM / bare-metal check: verify tray tooltip updates live to `ASIO: asio_host_test64.exe` / `ProTools.exe` while streaming without `STATUS_DEVICE_BUSY`, live buffer/Safe Mode switch, `Volume` slider sync, and clean `uninstall.bat`.

---

## 6. Decisions Left to the Builder

- Exact pixel coordinates, margins, font point sizes (`MS Shell Dlg 2` / `Segoe UI` 9pt), and GDI icon drawing details inside `panel_ui.cpp` / `panel_ui.rc`, provided they match the clean 5-tab Thesycon visual hierarchy and render crisply at 100%–200% DPI.
- Exact IPC primitive for `Local\DsOrcaAsioConfigChanged` (e.g., named manual-reset event + monotonic `ConfigGeneration` `REG_DWORD` in `HKCU\Software\DS-ORCA-MK3\ASIO` polled/waited by a non-RT helper thread in `CDsOrcaAsio`) so multiple rapid UI changes coalesce cleanly without touching the real-time ASIO audio thread.
- Adding a root `LICENSE` (MIT) file in the repo if not already present so GitHub displays the MIT badge alongside the `About` tab disclosure.
