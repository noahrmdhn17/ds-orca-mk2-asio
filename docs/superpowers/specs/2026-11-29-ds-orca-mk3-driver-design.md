# DS-ORCA MK3 Native Windows 8.1 / 10 / 11 Audio & ASIO Driver — Design Specification

**Date:** 2026-11-29  
**Device:** Dolphin Sound DS-ORCA MK3 (`USB\VID_0D8C&PID_0270&REV_0104`)  
**Status:** Approved

---

## 1. Intent & Why

The **Dolphin Sound DS-ORCA MK3** is a class-compliant USB Audio Class 2.0 (UAC2) 2-in/2-out audio interface built on C-Media silicon (`VID_0D8C&PID_0270`). It works natively with Core Audio on macOS, but has two major problems on Windows:

1. **No Windows 8.1 support:** Windows 8.1 predates Microsoft's inbox `usbaudio2.sys` driver (introduced in Windows 10 version 1703), leaving the interface completely unrecognized on Windows 8.1.
2. **No native ASIO / multi-client behavior on Windows 10/11:** Microsoft's inbox `usbaudio2.sys` provides only WDM/WASAPI endpoints without native ASIO. Using Pro Tools requires wrapper layers like ASIO4ALL, which add overhead and exclusively lock the audio hardware—preventing other applications (sample library browsers, web browsers, media players, system audio) from playing simultaneously.

**Goal:** Build a native Windows kernel audio + ASIO 2.3 driver stack for the DS-ORCA MK3 so that:
- It installs and runs natively on an **airgapped 64-bit Windows 8.1 Mac mini (Test-Signing enabled)** running **Pro Tools 12.5 (64-bit)**, as well as **64-bit Windows 10/11**.
- Pro Tools 12.5 sees a native, low-latency, full-duplex 2-in/2-out ASIO device.
- Standard Windows apps (browsers, sample players, OS audio via WDM/WASAPI Shared Mode) continue playing simultaneously alongside an open Pro Tools session—even when Windows Shared Mode and Pro Tools are configured at **different sample rates**—with zero third-party wrappers or manual workarounds.

---

## 2. Verified Hardware Specification (Live USB Descriptor Recon)

Live descriptor inspection of the attached hardware (`USB\VID_0D8C&PID_0270&REV_0104`) confirmed the exact USB topology:

- **Device Descriptor:**
  - `bcdUSB`: `0x0201` (USB 2.0 High-Speed, `125 µs` microframes)
  - Device Class/SubClass/Protocol: `0xEF / 0x02 / 0x01` (IAD Composite Device, parent `usbccgp.sys`)
  - `idVendor`: `0x0D8C` (C-Media Electronics, Inc.), `idProduct`: `0x0270`, `bcdDevice`: `0x0104`
  - Strings: `iManufacturer` = `"CY"`, `iProduct` = `"DS-ORCA MK3"`, `iSerialNumber` = `0` (none). Other ROM strings include `"USB2.0 Audio Device"`, `"Speaker"`, `"SPDIF Output"`, `"Microphone In"`, `"SPDIF Input"`, `"USB2.0 Digital Audio Device"`, `"Line In"`, `"USB2.0 Headset Device"`, `"Headphone"`.

- **Function 0 (`MI_00`, IAD Interfaces 0–2, UAC2 `01/00/20`):**
  - **Interface 0 (Audio Control, `01/01/20`):**
    - `AC_HEADER`: `bcdADC=0x0200`, `bCategory=0x0A`, `wTotalLength=153`.
    - `EP 0x8F`: Interrupt IN (`bmAttributes=0x03`, `wMaxPacketSize=6`, `bInterval=4`).
    - **Clock Sources:**
      - `CS 0x0D` (Playback): `bmAttributes=0x07` (internal programmable clock, **synced to SOF**), `bmControls=0x07` (Clock Frequency R/W, Clock Validity R-only).
      - `CS 0x0F` (Capture): `bmAttributes=0x03` (internal programmable clock, **not SOF-synced**), `bmControls=0x07` (Clock Frequency R/W, Clock Validity R-only).
    - **Playback Path:** USB Streaming Input Terminal `0x01` (`type=0x0101`, `clk=0x0D`, `ch=0`) → Mixer Unit `0x12` (`nrIn=2`, sources `[0x01, 0x11]`, `ch=2`) → Feature Unit `0x09` (master mute R/W `0x03`, ch1/ch2 volume R/W `0x0C`) → Speaker Output Terminal `0x05` (`type=0x0301`, `clk=0x0D`).
    - **Direct Monitor Path (Hardware):** Line Input Terminal `0x03` (`type=0x0603`, `clk=0x0F`, `ch=2`, `chCfg=0x00000003` FL/FR) → Feature Unit `0x11` (master mute+volume R/W `0x0F`) → Mixer Unit `0x12`. (Analog direct monitoring/loopback is also handled physically on the hardware.)
    - **Capture Path:** Line Input Terminal `0x03` (`clk=0x0F`, 2ch FL/FR) → Feature Unit `0x0B` (master mute+volume R/W `0x0F`) → USB Streaming Output Terminal `0x07` (`type=0x0101`, `clk=0x0F`).
  - **Interface 1 (Playback Audio Streaming, `01/02/20`, 2ch Stereo FL/FR, `AS_GEN` linked to `IT 0x01`):**
    - `Alt 0`: Zero-bandwidth (`iInterface=11` `"Headphone"`).
    - `Alt 1`: Type I PCM, 16-bit (`bSubslotSize=2`, `bBitResolution=16`), `EP 0x03` Isoch OUT **Synchronous** (`bmAttributes=0x0D`), `wMaxPacketSize=104`, `bInterval=1` (`125 µs`).
    - `Alt 2`: Type I PCM, 24-bit packed (`bSubslotSize=3`, `bBitResolution=24`), `EP 0x03` Isoch OUT **Synchronous** (`bmAttributes=0x0D`), `wMaxPacketSize=156`, `bInterval=1` (`125 µs`).
    - *Key hardware detail:* Playback is **Synchronous OUT** with **no explicit feedback endpoint**.
  - **Interface 2 (Capture Audio Streaming, `01/02/20`, 2ch Stereo FL/FR, `AS_GEN` linked to `OT 0x07`):**
    - `Alt 0`: Zero-bandwidth (`iInterface=6` `"Microphone In"`).
    - `Alt 1`: Type I PCM, 16-bit (`bSubslotSize=2`, `bBitResolution=16`), `EP 0x81` Isoch IN **Asynchronous** (`bmAttributes=0x05`), `wMaxPacketSize=104`, `bInterval=1` (`125 µs`).
    - `Alt 2`: Type I PCM, 24-bit packed (`bSubslotSize=3`, `bBitResolution=24`), `EP 0x81` Isoch IN **Asynchronous** (`bmAttributes=0x05`), `wMaxPacketSize=156`, `bInterval=1` (`125 µs`).

- **Function 1 (`MI_03`, IAD Interface 3, HID `03/00/00`):**
  - `EP 0x84`: Interrupt IN (`wMaxPacketSize=16`, `bInterval=4`). Remains untouched on Windows inbox `HidUsb.sys`.

*Note on Dual Clocks & Bandwidth:* Playback (`CS 0x0D`, `bmAttributes=0x07`, SOF-synced) and Capture (`CS 0x0F`, `bmAttributes=0x03`, free-running) are exposed as independent clock entities in UAC2 descriptors, and `wMaxPacketSize=156` at 24-bit stereo (26 frames/microframe max) supports sample rates up to 192 kHz (24 frames/microframe nominal + jitter margin).

---

## 3. Goals, Non-Goals, and Anti-Goals

### Goals
1. Native driver binding for `USB\VID_0D8C&PID_0270&MI_00` on **64-bit Windows 8.1 (Test Mode)** and **64-bit Windows 10/11**.
2. Full-duplex 2-in/2-out native **ASIO 2.3** support tailored for **Pro Tools 12.5 (64-bit)**, plus 32-bit ASIO COM DLL registration for 32-bit hosts.
3. **True multi-client audio at any sample rate:** Windows WDM/WASAPI Shared Mode playback (sample browsers, web browsers, OS audio) plays simultaneously while Pro Tools 12.5 holds an active ASIO session—including when Windows Shared Mode and Pro Tools are set to mismatched sample rates—with zero exclusive locking.
4. **Self-contained offline deployment bundle** (`.sys`, `.inf`, `.cat`, test root `.cer`, x64/x86 ASIO DLLs, `install.bat` / `uninstall.bat`) requiring zero internet access on the airgapped Mac mini.
5. Minimal ASIO Control Panel showing connection status, active sample rate, buffer size selection, reported latency, and xrun counter.

### Non-Goals
1. EV code-signing or Microsoft WHQL attestation for stock Secure Boot Windows.
2. Software DSP/EQ/Xear effects, virtual software loopback channels, or a full hardware mixer GUI.
3. 32-bit Windows kernel driver (`x86` `.sys`) or support for non-DS-ORCA MK3 interfaces.

### Anti-Goals
1. Exclusive locking of Windows audio—or muting/forcing manual Windows sample-rate changes—when Pro Tools opens ASIO.
2. Depending on ASIO4ALL, FlexASIO, Voicemeeter, or network access on the target Mac mini.
3. Kernel instability (BSODs on hot-unplug, sleep/resume, sample-rate switch, or DAW close/reopen).

---

## 4. Constraints & Environments

- **Primary studio target:** Airgapped Mac mini running **64-bit Windows 8.1** in Test-Signing mode (`bcdedit /set testsigning on`) with **Pro Tools 12.5 (64-bit)**.
- **Development host:** 64-bit Windows 11 IoT Enterprise LTSC (build 26100) with the DS-ORCA MK3 attached, **VMware Workstation** installed, and `ProTools.exe` (`12.5.0.0`) present. Bare-metal Windows 11 stays clean (no forced bare-metal Test-Signing or Driver Verifier required). Visual Studio / WDK are not currently installed and will be provisioned during implementation.
- **Pre-deployment test target:** Local **VMware Workstation Windows 8.1 x64 VM** (Windows 8.1 ISO currently being downloaded by user), configured in Test-Signing mode with Driver Verifier enabled and USB 2.0/3.0 isochronous device passthrough of the DS-ORCA MK3.
- **Kernel ABI & zero external runtime dependency:** Pure **WDM + PortCls WaveRT** targeting Windows 8.1 x64 (`NTDDI_WINBLUE` / `_WIN32_WINNT=0x0603`) with **no KMDF runtime dependency**, eliminating KMDF co-installer or Windows 8.1 inbox version mismatches on airgapped deployments.
- **Pro Tools 12.5 ASIO expectations:** Power-of-two buffer sizes (`64, 128, 256, 512, 1024, 2048` samples), synchronized 2-in/2-out channels, accurate `getLatencies()`, reliable `kAsioResetRequest` handling on rate/buffer changes, and `outputReady()` support.

---

## 5. Approaches Considered & Chosen Approach

1. **Approach 1 — Full Custom Kernel UAC2 + WaveRT + Native ASIO Driver *(Chosen)*:**  
   Single custom pure-WDM/PortCls `.sys` (USB 2.0 Isoch UAC2 + WaveRT/Topology miniports + kernel multi-client mixer with resampler + private ASIO shared-memory IOCTL) paired with native x64/x86 ASIO COM DLLs. Chosen because zero-workaround mismatched-rate multi-client audio, clean Windows 8.1 x64 compatibility, low latency, single Device Manager presence, and full source ownership are all met cleanly.
2. **Approach 2 — WinUSB User-Mode UAC2/ASIO Engine + Thin Kernel Virtual Audio Bridge *(Rejected)*:**  
   Uses inbox `WinUSB.sys` + user-mode audio service + separate virtual WaveRT driver. Rejected due to the extra kernel↔user hop, background service management, and split device architecture.
3. **Approach 3 — Reverse-Engineer & Adapt an Existing C-Media Windows 8.1 OEM Driver *(Evaluated & Dropped)*:**  
   Real C-Media `CMUSBDAC` / `CMUAC` OEM drivers typically lack an in-kernel sample-rate converter (requiring manual Windows rate matching or stalling/locking WDM during ASIO) and carry closed-source Sync-OUT/topology risks. Dropped in favor of building our custom driver directly.

---

## 6. Pre-Kernel Hardware & Protocol Recon Spike (Reverse Engineering)

Before writing kernel USB streaming code, perform targeted user-mode / read-only USB recon against the live DS-ORCA MK3 (and optionally trace Microsoft's inbox `usbaudio2.sys` initialization of `VID_0D8C&PID_0270` on Windows 11 via USB capture / ETW or WinUSB inside the VM) to empirically record:
- Exact `CUR` and `RANGE` supported sample-rate tables reported by `CS 0x0D` and `CS 0x0F` (expected: 44.1, 48, 88.2, 96, 176.4, 192 kHz).
- Clock-switching settling time and `CS_CLOCK_VALID_CONTROL` (`CLK_VALID`) behavior across rate transitions.
- Whether `CS 0x0D` (SOF-synced, `bmAttributes=0x07`) and `CS 0x0F` (free-running, `bmAttributes=0x03`) drift relative to each other over multi-minute full-duplex runs, or share a locked physical clock domain.
- `FU 0x09`, `FU 0x0B`, `FU 0x11`, and `MIXER 0x12` control requests/ranges and 24-bit packed `Alt 2` byte ordering on `EP 0x03` / `EP 0x81`.

---

## 7. Detailed Architecture — Custom Driver Stack

### 7.1 Component A: Kernel-Mode Driver (`ds_orca_uac2.sys`)
- **Architecture & Target:** Pure **WDM + PortCls WaveRT** + WDM USB lower edge (`NTDDI_WINBLUE` / Windows 8.1 x64+, zero KMDF dependency). Binds exclusively to `USB\VID_0D8C&PID_0270&MI_00`; `MI_03` stays on inbox `HidUsb.sys`.

#### USB UAC2 Streaming Engine
- **Initialization (`IRP_MN_START_DEVICE`):**
  - Parses USB configuration descriptors dynamically; locates and validates `IF 0` (`CS 0x0D`/`0x0F`, `FU 0x09`/`0x0B`), `IF 1` (`EP 0x03`), and `IF 2` (`EP 0x81`), then queries and caches the hardware sample-rate table from `CS 0x0D`/`0x0F`.
- **Clock & Alt-Setting Management:**
  - Selects `Alt 2` (24-bit packed PCM, 3 bytes/sample, 6 bytes/stereo frame) on both `IF 1` and `IF 2` when streaming.
  - Sets matching frequencies on both `CS 0x0D` and `CS 0x0F` and polls/waits for clock validity before queuing isochronous URBs.
- **High-Speed Isochronous Ring:**
  - Maintains continuous in-flight rings of High-Speed isochronous URBs (`USBD_ISO_PACKET_DESCRIPTOR` per `125 µs` microframe; e.g., 8 microframes = 1 ms per URB, 4–8 URBs in flight per pipe) using `USBD_START_ISO_TRANSFER_ASAP` on startup and continuous re-queuing on completion.
  - **Synchronous OUT (`EP 0x03`) Fractional Cadence Accumulator:** For non-integer microframe rates (`44.1 kHz` = `5.5125` frames/µframe, `88.2 kHz` = `11.025`, `176.4 kHz` = `22.05`), uses a fixed-point phase accumulator so per-microframe sample counts alternate cleanly (e.g., 5 vs. 6 frames at 44.1 kHz) with zero cumulative drift.
  - **Asynchronous IN (`EP 0x81`) Clock-Domain Handling:** Consumes actual returned packet lengths (`Packet[i].Length`) into a capture ring buffer. If the recon spike reveals measurable drift between `CS 0x0F` (Async IN, free-running) and `CS 0x0D` (Sync OUT, SOF-synced), includes an adaptive slip/drift-compensated sample FIFO so full-duplex ASIO stays phase-aligned without glitches over long sessions.
- **PnP / Power Safety:**
  - Uses rundown protection (`EX_RUNDOWN_REF`) and explicit `IoCancelIrp` drain on all in-flight URBs during surprise removal (`IRP_MN_SURPRISE_REMOVAL`), `IRP_MN_REMOVE_DEVICE`, and `D0`→`Dx` power transitions before freeing MDLs or device extensions.

#### PortCls WaveRT & Topology Miniports
- Exposes standard Windows audio endpoints:
  - **Render:** `Speakers (DS-ORCA MK3)` (2ch stereo, 24-bit / 32-bit PCM via WaveRT cyclic buffer).
  - **Capture:** `Line (DS-ORCA MK3)` (2ch stereo, 24-bit / 32-bit PCM via WaveRT cyclic buffer).
  - **Topology:** Minimal topology filter exposing master/channel volume and mute nodes mapped to `FU 0x09` / `FU 0x0B` (with safe software fallback if any hardware FU quirk is observed in the recon spike).
- **WaveRT Clocking:** `GetPosition()` reports hardware DMA progression derived directly from the USB isochronous completion counter so Windows Audio Engine stays phase-locked with USB timing.

#### Kernel Multi-Client Mixer & Sample-Rate Arbitrator *(Our Call)*
- The unified kernel USB streaming engine owns `EP 0x03` and `EP 0x81` exclusively and stays active whenever **either** ASIO **or** any WaveRT stream is in `KSSTATE_RUN`.
- **Sample-Rate Arbitrator:**
  - *WaveRT only:* Hardware runs at the sample rate requested by Windows Audio Engine.
  - *ASIO active:* ASIO owns the hardware clock rate. When ASIO starts (or changes sample rate), the engine switches `CS 0x0D`/`0x0F` to the ASIO rate.
  - *Simultaneous WaveRT + ASIO:*
    - If Windows Audio Engine runs at the **same** sample rate as ASIO, WaveRT render samples are added directly (with 64-bit/32-bit saturating clip protection) into the outgoing hardware mix alongside ASIO output samples.
    - If Windows Audio Engine runs at a **different** sample rate (e.g., Windows Shared Mode at 48 kHz while Pro Tools runs at 44.1 kHz or 96 kHz), a lightweight lock-free fixed-point linear/Hermite resampler inside the kernel mixer resamples the WaveRT render stream to the active ASIO hardware rate before summing—ensuring external Windows audio plays cleanly with zero silent dropouts or manual settings changes.
    - Capture samples from `EP 0x81` are fanned out simultaneously to both the ASIO input buffer and any active WaveRT capture ring (resampled if WaveRT capture runs at a different rate).
  - When ASIO stops or closes, active WaveRT streams continue seamlessly without tearing down Windows audio.

#### Private Kernel↔ASIO Interface
- Registers custom PnP device interface GUID (`GUID_DEVINTERFACE_DSORCA_ASIO`) opened by the user-mode ASIO DLL via `CreateFileW` + `DeviceIoControl`.
- **IOCTLs:**
  - `IOCTL_DSORCA_GET_CAPS`: Hardware supported sample rates, min/max/preferred/granularity buffer sizes, channel counts, and fixed safety/hardware latency.
  - `IOCTL_DSORCA_SET_SAMPLE_RATE`: Validates and applies hardware sample rate.
  - `IOCTL_DSORCA_PREPARE_BUFFERS`: Allocates locked non-paged kernel double-buffers (`2 × bufferSamples × 2in + 2out × 4 bytes`), maps them into the calling process virtual space via `MmMapLockedPagesSpecifyCache(UserMode)`, and takes a user-mode buffer-switch `KEVENT` handle via `ObReferenceObjectByHandle`.
  - `IOCTL_DSORCA_START` / `IOCTL_DSORCA_STOP`: Activates/deactivates the ASIO streaming slot on the unified kernel engine; sets the `KEVENT` atomically at each half-buffer boundary with the active buffer toggle index (`0`/`1`) and QPC timestamp in shared header memory.
  - `IOCTL_DSORCA_RELEASE_BUFFERS`: Unmaps user-mode MDL mappings and dereferences the event handle (also cleaned up defensively on `IRP_MJ_CLEANUP` / `IRP_MJ_CLOSE` if a DAW crashes).
  - `IOCTL_DSORCA_GET_STATUS`: Returns connection state, active sample rate, buffer size, and xrun counter.

---

### 7.2 Component B: User-Mode ASIO 2.3 COM DLLs (`ds_orca_asio64.dll` & `ds_orca_asio32.dll`)
- **COM & Registry Registration:**
  - Implements standard `IASIO` COM in-process server (`DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`, `DllUnregisterServer`).
  - Registered under `HKLM\SOFTWARE\ASIO\DS-ORCA MK3` (`x64`) and `HKLM\SOFTWARE\WOW6432Node\ASIO\DS-ORCA MK3` (`x86`), with matching `CLSID\InprocServer32` (`ThreadingModel = Both`).
- **Channel & Sample Format:**
  - Exposes 2 inputs (`DS-ORCA In 1`, `DS-ORCA In 2`) and 2 outputs (`DS-ORCA Out 1`, `DS-ORCA Out 2`).
  - Sample type: `ASIOSTInt32LSB` (32-bit signed integer container holding MSB-aligned 24-bit PCM; kernel packs/unpacks 24-bit 3-byte USB subslots).
- **Buffer Sizes & Timing:**
  - Supported sizes: `64, 128, 256, 512, 1024, 2048` samples (default `256`, persisted in `HKCU\Software\DS-ORCA-MK3\ASIO`).
  - Dedicated real-time worker thread elevated via MMCSS (`AvSetMmThreadCharacteristicsW(L"Pro Audio", ...)`), waiting on the shared `KEVENT`, reading timestamp + toggle index from shared memory, invoking `callbacks->bufferSwitchTimeInfo()`, and supporting `outputReady()`.
  - Handles `kAsioResetRequest` cleanly when buffer size or sample rate changes externally, and notifies the host on USB surprise removal.
- **Minimal ASIO Control Panel (`IASIO::controlPanel()`):**
  - Clean Win32 dialog hosted directly inside the ASIO DLL (no separate background tray app or Windows service).
  - Displays: device connection state, active sample rate, buffer size selector (`64–2048`), reported input/output latency (samples & ms), and xrun counter. Changing buffer size persists to registry and triggers `kAsioResetRequest` if streaming.

---

## 8. Packaging, Test-Signing & Offline Deployment

Because the Windows 8.1 Mac mini is **completely airgapped** and running in **Test-Signing mode**, deployment must be 100% self-contained:

1. **Code Signing & Windows 8.1 ABI Validation:**
   - Generate a project-local SHA-256 self-signed root/code-signing certificate (`DS-ORCA MK3 Test Root`, `.pfx` + public `.cer`).
   - Build INF catalog with `Inf2Cat` targeting `6_3_X64,10_X64` (Windows 8.1 x64 and Windows 10/11 x64).
   - Sign both `.sys` and `.cat` with `SignTool`.
   - Statically verify `ds_orca_uac2.sys` import tables against Windows 8.1 x64 kernel exports (`ntoskrnl.exe`, `portcls.sys`, `usbd.sys`, `hal.dll`) to ensure zero post-8.1 API dependencies.
2. **Offline Installer Bundle (`dist/ds-orca-mk3-driver/`):**
   - Contains: `ds_orca_uac2.sys`, `ds_orca_uac2.inf`, `ds_orca_uac2.cat`, `ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `ds_orca_test_root.cer`, `install.bat`, and `uninstall.bat`.
   - `install.bat` (elevated):
     1. Checks Test-Signing mode status and notifies if disabled.
     2. Installs `ds_orca_test_root.cer` into `LocalMachine\Root` and `LocalMachine\TrustedPublisher` via `certutil` (offline, zero network calls).
     3. Stages and binds the driver via `pnputil /add-driver ... /install`.
     4. Copies and registers both x64 (`System32` + `regsvr32`) and x86 (`SysWOW64` + `%SystemRoot%\SysWOW64\regsvr32.exe`) ASIO DLLs.
   - `uninstall.bat` (elevated): unregisters both ASIO DLLs and removes the PnP driver package cleanly via `pnputil`.

---

## 9. Verification Plan

1. **Phase A — Local VMware Windows 8.1 x64 VM (Test Mode + Driver Verifier + USB Passthrough):**
   - Run offline `install.bat`, validate Test-Signing signatures (`signtool verify /pa /kp`), and enable Driver Verifier stress checks (pool tracking, I/O verification, special pool).
   - Multi-client functional test: run full-duplex ASIO test host (`2-in/2-out` at `44.1, 48, 96, 192 kHz`, buffers `64–512`) while simultaneously playing Windows WASAPI Shared Mode audio at both matching and mismatched rates (e.g., `48 kHz` Windows + `44.1 kHz` ASIO), verifying clean mixed output and zero exclusive locking.
   - Fault/lifecycle stress: repeated ASIO open/close, mid-session sample-rate switch, hot-unplug while streaming, sleep/resume, and clean `uninstall.bat` (zero BSODs, zero leaked handles/IRPs).
2. **Phase B — Target Airgapped Mac Mini (64-bit Windows 8.1 Test Mode + Pro Tools 12.5):**
   - Copy bundle via USB flash drive and run `install.bat` completely offline.
   - Launch **Pro Tools 12.5 (64-bit)** → Setup → Playback Engine → select **DS-ORCA MK3**.
   - Test 2-in/2-out recording and playback across `44.1 kHz`, `48 kHz`, and `96 kHz` at `64`, `128`, `256`, and `512` sample buffers.
   - While Pro Tools 12.5 remains open (idle and playing), launch external media player / sample library browser and confirm simultaneous audio playback through DS-ORCA MK3 outputs with zero dropouts or ASIO4ALL/Voicemeeter workarounds.
   - Test clean unplug/replug recovery and reboot.
   - *(Optional secondary verification on the Windows 11 dev host / Win 10 VM if desired after Win 8.1 passes.)*

---

## 10. Design Calls Made on Your Behalf (For Your Review)

1. **Pure WDM + PortCls (No KMDF Dependency):** Keeps `ds_orca_uac2.sys` free of KMDF co-installer or inbox version mismatches on airgapped Windows 8.1 x64.
2. **64-bit Kernel Driver Only, Dual-Arch ASIO DLLs:** The kernel `.sys` targets 64-bit Windows 8.1+ (`NTDDI_WINBLUE` x64), while ASIO DLLs ship in both x64 (for Pro Tools 12.5) and x86 (for any 32-bit audio tools).
3. **Built-In Kernel Resampler on WDM Mix-In/Out:** Automatically bridges mismatched Windows Shared Mode vs. Pro Tools sample rates so external audio always plays cleanly without manual sample-rate switching.
4. **Minimal In-DLL Control Panel:** Settings (buffer size, status, latency, xrun counter) live in a lightweight Win32 dialog inside `IASIO::controlPanel()` with no background system-tray app or Windows service.
5. **VM-First Kernel Testing:** Live kernel bring-up and Driver Verifier stress tests run inside the VMware Windows 8.1 x64 VM via USB passthrough first, keeping bare-metal Windows 11 untouched.
6. **Leave HID Function Untouched:** `MI_03` stays bound to Microsoft inbox `HidUsb.sys`.

---

## 11. Left to the Builder

- Provisioning Visual Studio Build Tools + WDK (`10.0.x` targeting `NTDDI_WINBLUE`) on the dev host.
- Exact source tree layout, synchronization primitives, URB ring queue depth tuning, fixed-point resampler coefficients, and Win32 control-panel dialog layout.
- Cleanroom `IASIO` COM header definition vs. Steinberg ASIO SDK header integration.
