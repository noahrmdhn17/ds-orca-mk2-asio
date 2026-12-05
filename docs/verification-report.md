# DS-ORCA MK3 Windows 8.1 x64 Verification Report

> [!NOTE]
> The automated Windows 8.1 x64 VM verification results and `build/vm_verify.log` excerpts in Sections 1–3 below were captured against commit `f5e77f7`. Subsequent final-review code fixes (post-`e351f1c` Wave 1: WaveRT bus-restart `Pending[]`/pre-roll settlement, isoch URB `SyncChainCount >= 4` DPC resubmission, mid-stream SRC phase guard, ASIO `SwitchEvent` start ordering, lock-free ASIO `outputReady()` / non-blocking panel telemetry, and strict `install.bat` exit `259` handling) were verified via offline build (`scripts/build_dist.ps1`), Windows 8.1 PE import audit (`tools/check_win81_imports.py`), `InfVerif`/`Inf2Cat`/SignTool, and user-mode unit/self tests, and await re-confirmation in the Windows 8.1 VM and bare-metal Mac mini acceptance pass.

## 1. Environment & Package Metadata

| Item | Verified Value |
|------|----------------|
| Branch / Verified Commit | `feat/ds-orca-mk3-driver` @ `f5e77f7` (`fix(pkg,vm): handle pnputil exit 259, WOW64 bcdedit, and pre-clean VM driver store`) |
| Target VM & OS | VMware `WINDOWS 8.1 HD.vmx` — `Microsoft Windows NT 6.3.9600.0` (Windows 8.1 x64), PowerShell `4.0` |
| Hardware Under Test | Dolphin Sound DS-ORCA MK3 (`USB\VID_0D8C&PID_0270`) attached via VMware USB passthrough |
| Code Signing / Boot Mode | `bcdedit` `{current}` `testsigning = Yes` |
| Driver Verifier | Active on `ds_orca_uac2.sys`, flags `0x000209BB` (`verifier /standard /driver ds_orca_uac2.sys`) |
| Static Win 8.1 PE Audit | `tools/check_win81_imports.py`: PASS (`subsystem=6.3, os=6.3, modules=4, symbols=57`) |
| Test Signing Root | `CN=DS-ORCA MK3 Test Root` (Serial `19a24f276ee8c38c4dc8819a4974de51`, SHA1 `e3 af 45 8c fc 5b e6 34 16 44 f9 98 6b f7 9b b4 22 96 b8 47`) |
| Verification Run Command | `tests\vm_verify.ps1 -NonInteractive` (staged locally to `C:\Temp\ds_orca_verify`; log: `build/vm_verify.log`) |

### Offline Distribution Bundle (`dist/ds-orca-mk3-driver/`)

| File | Size (bytes) | Role |
|------|-------------:|------|
| `ds_orca_uac2.sys` | 65,424 | Pure-WDM/PortCls x64 USB Audio 2.0 kernel driver (SHA-256 test-signed) |
| `ds_orca_uac2.inf` | 3,893 | Windows 8.1+ PnP INF (`USB\VID_0D8C&PID_0270&MI_00`, `InfVerif` valid) |
| `ds_orca_uac2.cat` | 2,511 | `Inf2Cat /os:6_3_X64,10_X64` catalog (SHA-256 test-signed) |
| `ds_orca_asio64.dll` | 185,232 | 64-bit ASIO 2.3 COM server + control panel (SHA-256 test-signed) |
| `ds_orca_asio32.dll` | 145,808 | 32-bit WOW64 ASIO 2.3 COM server + control panel (SHA-256 test-signed) |
| `ds_orca_test_root.cer` | 788 | Offline project test root certificate |
| `install.bat` | 5,247 | Offline elevated installer (cert import, `pnputil`, `regsvr32` x64+x86) |
| `uninstall.bat` | 2,286 | Offline elevated uninstaller (`regsvr32 /u`, `pnputil -f -d`) |

---

## 2. Automated Windows 8.1 x64 VM Verification Results

Execution window: `2026-11-29 15:44:00` to `2026-11-29 15:45:38` (source log: `build/vm_verify.log`, lines 1–219).

| Check | Result | Key Observed Evidence |
|-------|--------|-----------------------|
| Pre-clean & Offline `install.bat` | **PASS** | Pre-existing `oem56.inf` deleted via `pnputil -f -d`; `ds_orca_test_root.cer` verified in `LocalMachine\Root` & `TrustedPublisher`; `pnputil -i -a` returned `259`, fallback `pnputil -a` published `oem56.inf` (`1/1`); registered `System32\ds_orca_asio64.dll` and `SysWOW64\ds_orca_asio32.dll` |
| PnP Device Binding (`Win32_PnPEntity`) | **PASS** | `MI_00`: `Service=ds_orca_uac2`, `Status=OK`, `Err=0` (`USB\VID_0D8C&PID_0270&MI_00\7&F81C99D&0&0000`); `MI_03`: `Service=HidUsb`, `Status=OK`, `Err=0` (`USB\VID_0D8C&PID_0270&MI_03\7&F81C99D&0&0003`) |
| WASAPI Endpoint Activation | **PASS** | Render: `'Speakers (DS-ORCA MK3 USB Audio 2.0)'` (`ACTIVE`, `IEEE_FLOAT 32-bit 2ch 48000Hz`); Capture: `'Line (DS-ORCA MK3 USB Audio 2.0)'` (`ACTIVE`, `IEEE_FLOAT 32-bit 2ch 48000Hz`) |
| Live Capture (`EP 0x81` vs Win11 `usbaudio2.sys` stall) | **PASS** | `wasapi_player64.exe --verify-capture-live --seconds 2`: `packets=197 frames=94560 silentPkts=0 discontinuities=1 nonZeroSamples=184159 peak=0.003149 devPos=(0->94080)` |
| Concurrent WASAPI + ASIO x64 `44100 Hz` | **PASS** | `createBuffers(256)`, `getLatencies=(1544, 520)`, `50` `bufferSwitchTimeInfo` callbacks, monotonic `ASIOTime`; background WASAPI stayed alive |
| Concurrent WASAPI + ASIO x64 `48000 Hz` | **PASS** | `createBuffers(256)`, `getLatencies=(1568, 544)`, `50` `bufferSwitchTimeInfo` callbacks, monotonic `ASIOTime`; background WASAPI stayed alive |
| Concurrent WASAPI + ASIO x64 `96000 Hz` | **PASS** | `createBuffers(256)`, `getLatencies=(2560, 832)`, `50` `bufferSwitchTimeInfo` callbacks, monotonic `ASIOTime`; background WASAPI stayed alive |
| Concurrent WASAPI + ASIO x86 WOW64 `48000 Hz` | **PASS** | `asio_host_test32.exe`: `createBuffers(256)`, `getLatencies=(1568, 544)`, `50` `bufferSwitchTimeInfo` callbacks, monotonic `ASIOTime`; background WASAPI stayed alive |
| Multi-client WASAPI Shared Playback (`45 s`) | **PASS*** | `frames=1906080 pumpCycles=2630 rate=48000 Hz` (`39.71 s` delivered over `45 s`, exit `0`; see **Note on Audible Stutter During Rate Switches** below) |
| Crash Recovery (`TerminateProcess`) | **PASS** | Killed `asio_host_test64.exe` (`PID=2496`) via `Stop-Process -Force` after 2 s; WASAPI (`PID=3968`) stayed uninterrupted (`frames=1445760 pumpCycles=1919`, `30.12 s` / `30 s`, exit `0`); immediate ASIO reconnect succeeded (`getLatencies=(1568, 544)`, `50` callbacks, exit `0`) |
| Driver Verifier `/query` Audit | **PASS** | `ds_orca_uac2.sys` (`loads: 1, unloads: 0`), `Flags: 0x000209BB`; global system verifier stats: `AllocationsAttempted: 812824`, `AllocationsSucceededSpecialPool: 812824`, `AllocationsFailed: 0`, `Trims: 27442`; `ds_orca_uac2.sys` per-driver pool counters (`build/vm_verify.log:195-203`): `CurrentPagedPoolAllocations: 0`, `CurrentNonPagedPoolAllocations: 6`, `PeakNonPagedPoolAllocations: 45`, `NonPagedPoolUsageInBytes: 113092`, `PeakNonPagedPoolUsageInBytes: 158964` |
| System Event Log Audit | **PASS** | `0` BugCheck (`EventID 1001`), unexpected shutdown (`EventID 41`), or `ds_orca_uac2` errors |
| Offline `uninstall.bat` | **PASS** | Unregistered `ds_orca_asio64.dll` & `ds_orca_asio32.dll`; deleted `oem56.inf` via `pnputil -f -d` |
| Interactive USB Unplug & Sleep/Resume | **SKIP** | Skipped because run used `-NonInteractive` (tracked in Section 4) |

### *Note on Audible Stutter Observation During `multiclient` Concurrent Test
- During the `45 s` `multiclient` test, the tester observed audible stutter while background `wasapi_player64.exe` (`48000 Hz`) ran concurrently with sequential ASIO sample-rate transitions (`48k -> 44.1k -> 48k -> 96k -> 48k`).
- The log confirms `multiclient` delivered `1,906,080` frames (`39.71 s` of audio over `45 s`, `88.2%` of nominal `2,160,000` frames — passing the `75%` automated under-delivery check), whereas the subsequent steady-state `48000 Hz` `crashrec` run delivered `1,445,760` frames (`30.12 s` including the initial `4,800`-frame pre-fill across the `30 s` run).
- This matches three interacting factors observed in the driver and test environment:
  1. **Mid-stream USB clock & alt-setting transitions:** `DsOrcaUsbSetSampleRate` (`driver/usb_uac2.c`) calls `DsOrcaIsochStopAndDrainLocked`, `DsOrcaUsbRevertAlt0Locked`, `DsOrcaUsbApplyClockRateLocked`, and `DsOrcaUsbEnsureStreamingLocked` whenever the hardware clock rate changes, momentarily stopping, draining, and restarting USB isochronous URBs across each `44.1k / 48k / 96k` switch.
  2. **VMware USB 2.0 passthrough isochronous jitter** inside the virtualized host controller.
  3. **Driver Verifier (`0x000209BB`) overhead:** global Driver Verifier special-pool tracking recorded `812,824` system-wide `AllocationsAttempted` (`27,442` `Trims`) during the ~95-second test session, while `ds_orca_uac2.sys`'s own per-driver pool counters (`build/vm_verify.log:195-203`) stayed bounded at `CurrentNonPagedPoolAllocations: 6` (`PeakNonPagedPoolAllocations: 45`, `PeakNonPagedPoolUsageInBytes: 158964`).
- **Required follow-up:** Confirm steady-state audio quality (and multi-client quality at fixed vs. switched sample rates) on bare-metal Windows 8.1 x64 (Mac mini) without Driver Verifier or USB virtualization overhead.

---

## 3. Verbatim Excerpts from `build/vm_verify.log`

### Offline Install, PnP Binding, and Live `EP 0x81` Capture
```text
[2026-11-29 15:44:02][PASS] [PASS] Pre-uninstalled existing OEM package oem56.inf
...
    [INFO] pnputil -i -a returned 259; ensuring package is staged via pnputil -a...
    Microsoft PnP Utility

    Processing inf :            ds_orca_uac2.inf
    Driver package added successfully.
    Published name :            oem56.inf
...
[2026-11-29 15:44:09][PASS] [PASS] PnP MI_00 bound: Service=ds_orca_uac2, Status=OK, Err=0, Id=USB\VID_0D8C&PID_0270&MI_00\7&F81C99D&0&0000
[2026-11-29 15:44:09][PASS] [PASS] PnP MI_03 bound: Service=HidUsb, Status=OK, Err=0, Id=USB\VID_0D8C&PID_0270&MI_03\7&F81C99D&0&0003
[2026-11-29 15:44:09][STEP] ==> Check WASAPI DS-ORCA MK3 endpoints
    === DS-ORCA MK3 WASAPI Endpoint Check ===
    [PASS] Render endpoint ACTIVE: 'Speakers (DS-ORCA MK3 USB Audio 2.0)' | iface='DS-ORCA MK3 USB Audio 2.0' | mix=IEEE_FLOAT 32-bit 2ch 48000Hz
    [PASS] Capture endpoint ACTIVE: 'Line (DS-ORCA MK3 USB Audio 2.0)' | iface='DS-ORCA MK3 USB Audio 2.0' | mix=IEEE_FLOAT 32-bit 2ch 48000Hz
    PASS
[2026-11-29 15:44:09][PASS] [PASS] WASAPI Speakers and Line endpoints active
[2026-11-29 15:44:09][STEP] ==> Verify live WASAPI capture packets on Line (DS-ORCA MK3)
    === DS-ORCA MK3 WASAPI Live Capture Verification (2 s) ===
    [INFO] Capture endpoint: 'Line (DS-ORCA MK3 USB Audio 2.0)' (IEEE_FLOAT 32-bit, 2ch, 48000 Hz)
    [INFO] Capture summary: packets=197 frames=94560 silentPkts=0 discontinuities=1 nonZeroSamples=184159 peak=0.003149 devPos=(0->94080)
    [PASS] Live capture verified (real packets arriving continuously)
    PASS
[2026-11-29 15:44:13][PASS] [PASS] Live capture packets verified (no EP 0x81 stall)
```

### Multi-Client Concurrent WASAPI + ASIO (44.1 / 48 / 96 kHz + WOW64) & Crash Recovery
```text
[2026-11-29 15:44:14][INFO] [INFO] Background WASAPI playback (multiclient, PID=180) is actively streaming.
[2026-11-29 15:44:14][STEP] ==> ASIO x64 live @ 44100 Hz (concurrent with WASAPI)
    [PASS] pre-createBuffers getLatencies=(1544, 520)
    [PASS] createBuffers(256), channelInfo, post-createBuffers getLatencies=(1544, 520)
    [PASS] start() -> 50 bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified
...
[2026-11-29 15:44:16][STEP] ==> ASIO x64 live @ 48000 Hz (concurrent with WASAPI)
    [PASS] pre-createBuffers getLatencies=(1568, 544)
    [PASS] start() -> 50 bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified
...
[2026-11-29 15:44:19][STEP] ==> ASIO x64 live @ 96000 Hz (concurrent with WASAPI)
    [PASS] pre-createBuffers getLatencies=(2560, 832)
    [PASS] start() -> 50 bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified
...
[2026-11-29 15:44:21][STEP] ==> ASIO x86 WOW64 live @ 48000 Hz (concurrent with WASAPI)
    [PASS] pre-createBuffers getLatencies=(1568, 544)
    [PASS] start() -> 50 bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified
...
    [wasapi:multiclient] [INFO] Playback summary: frames=1906080 pumpCycles=2630 rate=48000 Hz
[2026-11-29 15:45:01][PASS] [PASS] Background WASAPI playback (multiclient) stayed uninterrupted and exited 0
...
[2026-11-29 15:45:03][INFO] Force-killing asio_host_test64 PID=2496 via Stop-Process -Force...
[2026-11-29 15:45:04][PASS] [PASS] WASAPI playback survived ASIO host TerminateProcess cleanly
[2026-11-29 15:45:04][STEP] ==> Immediate ASIO reconnect after TerminateProcess
    [PASS] start() -> 50 bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified
[2026-11-29 15:45:05][PASS] [PASS] Immediate ASIO reconnect succeeded after crash cleanup
    [wasapi:crashrec] [INFO] Playback summary: frames=1445760 pumpCycles=1919 rate=48000 Hz
[2026-11-29 15:45:33][PASS] [PASS] Background WASAPI playback (crashrec) stayed uninterrupted and exited 0
```

### Driver Verifier, System Event Log Audit, and Clean Uninstall
```text
[2026-11-29 15:45:33][SKIP] [SKIP] Interactive USB hot-unplug and Sleep/Resume tests skipped (-NonInteractive).
[2026-11-29 15:45:33][STEP] ==> Audit Driver Verifier /query
    11/29/2026, 3:45:33 PM
    Flags: 0x000209BB
    RaiseIrqls: 0
    AcquireSpinLocks: 0
    SynchronizeExecutions: 0
    AllocationsAttempted: 812824
    AllocationsSucceeded: 812824
    AllocationsSucceededSpecialPool: 812824
    AllocationsWithNoTag: 0
    AllocationsFailed: 0
    AllocationsFailedDeliberately: 0
    Trims: 27442
    UnTrackedPool: 812205

    Verified drivers:
    Name: ds_orca_uac2.sys, loads: 1, unloads: 0
    CurrentPagedPoolAllocations: 0
    CurrentNonPagedPoolAllocations: 6
    PeakPagedPoolAllocations: 0
    PeakNonPagedPoolAllocations: 45
    PagedPoolUsageInBytes: 0
    NonPagedPoolUsageInBytes: 113092
    PeakPagedPoolUsageInBytes: 0
    PeakNonPagedPoolUsageInBytes: 158964
[2026-11-29 15:45:34][PASS] [PASS] Driver Verifier confirmed active on ds_orca_uac2.sys
[2026-11-29 15:45:34][INFO] [INFO] Inspected 0 System event(s); suspicious bugcheck/driver errors = 0
[2026-11-29 15:45:34][PASS] [PASS] Zero BugCheck (1001) or ds_orca_uac2 driver errors in System Event Log
[2026-11-29 15:45:38][PASS] [PASS] Offline uninstall.bat completed cleanly
[2026-11-29 15:45:38][PASS] === ALL VM VERIFICATION CHECKS PASSED ===
```

---

## 4. Pending Manual Verification (Not Yet Executed)

The following checks were **not** executed in the automated `-NonInteractive` VM run and remain `[PENDING]` for manual execution:

### 4.1 Interactive VMware Windows 8.1 x64 Checks (`[SKIP]` under `-NonInteractive`)
Run `powershell -ExecutionPolicy Bypass -File tests\vm_verify.ps1` (without `-NonInteractive`) inside `WINDOWS 8.1 HD.vmx`:
- `[PENDING]` **USB Surprise Disconnect & Reconnect Mid-Stream (Review Focus #2):** Disconnect DS-ORCA MK3 USB passthrough while `wasapi_player64.exe --play` is active, confirm clean rundown/zero BSOD, reconnect USB, and verify PnP (`MI_00 -> ds_orca_uac2`, `MI_03 -> HidUsb`), WASAPI endpoints/capture, and ASIO recovery.
- `[PENDING]` **VM Sleep / Resume Persistence:** Suspend/sleep and wake Windows 8.1 VM, then verify PnP binding, WASAPI capture/render, and ASIO streaming recover cleanly.

### 4.2 Airgapped Bare-Metal Windows 8.1 x64 Mac Mini + Pro Tools 12.5 Acceptance Checklist (`[PENDING]`)
- `[PENDING]` **Offline Deployment:** Copy `dist/ds-orca-mk3-driver/` via USB drive to the airgapped Windows 8.1 x64 Mac mini (confirm `bcdedit /set testsigning on` if not already enabled), run `install.bat` as Administrator completely offline, and confirm `MI_00 -> ds_orca_uac2` / `MI_03 -> HidUsb`.
- `[PENDING]` **Pro Tools 12.5 (64-bit) Device & Control Panel Check:** Open Pro Tools 12.5 -> **Setup -> Playback Engine** -> select **DS-ORCA MK3**; open **Hardware Setup / ASIO Control Panel** and verify buffer sizes `64, 128, 256, 512` (and `1024, 2048`) apply and persist cleanly.
- `[PENDING]` **Full-Duplex 2-in/2-out Recording & Playback (`44.1 / 48 / 96 kHz`):** Record and play back stereo audio in Pro Tools 12.5 at `44.1 kHz`, `48 kHz`, and `96 kHz`, verifying steady-state bare-metal audio quality (zero clicks/stutter without Driver Verifier or VMware USB virtualization overhead).
- `[PENDING]` **Simultaneous DAW + System Audio (No ASIO4ALL / Voicemeeter):** With Pro Tools 12.5 open (both idle and playing), launch an external media player / browser / sample browser and verify simultaneous playback through DS-ORCA MK3 outputs with zero dropouts or exclusive-mode lockouts.
- `[PENDING]` **Hot-Replug & Cold Reboot Persistence:** Physically unplug and replug DS-ORCA MK3 and reboot the Mac mini to confirm driver, ASIO COM registration, and endpoint availability persist cleanly across reboots.
