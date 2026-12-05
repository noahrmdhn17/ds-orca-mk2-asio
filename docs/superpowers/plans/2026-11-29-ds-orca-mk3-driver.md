# DS-ORCA MK3 Native Windows 8.1/10/11 Audio & ASIO Driver Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build, verify, test-sign, and package a native pure-WDM/PortCls WaveRT USB Audio Class 2.0 kernel driver (`ds_orca_uac2.sys`) and dual-architecture ASIO 2.3 COM DLLs (`ds_orca_asio64.dll` / `ds_orca_asio32.dll`) for the Dolphin Sound DS-ORCA MK3 (`VID_0D8C&PID_0270`) targeting airgapped 64-bit Windows 8.1 (Pro Tools 12.5) and 64-bit Windows 10/11 with true mismatched-rate multi-client audio.

**Architecture:** A single pure-WDM + PortCls cyclic WaveRT x64 kernel driver binds to `MI_00`, owns `EP 0x03` (Synchronous Isoch OUT) and `EP 0x81` (Asynchronous Isoch IN), and mixes Windows WaveRT audio with an active ASIO stream inside the kernel using an integer-only DSP/UAC2 core (`core/*.c`). A WOW64-safe shared-memory MDL + `KEVENT` IOCTL bridge connects the kernel engine to x64/x86 ASIO 2.3 COM DLLs, while all user-space testable logic is unit-tested before VMware Windows 8.1 x64 VM kernel testing and offline Mac mini deployment.

**Tech Stack:** C11/C++17, Windows Driver Kit (WDK 10 targeting `NTDDI_WINBLUE` / `_WIN32_WINNT=0x0603`), PortCls WaveRT (`portcls.lib`, `usbd.lib`), Win32/COM/MMCSS (`avrt.lib`), MSVC (`cl`/`msbuild`), `Inf2Cat`, `SignTool`, Python 3.10, PowerShell.

**Spec:** `docs/superpowers/specs/2026-11-29-ds-orca-mk3-driver-design.md`

---

## Global Constraints

- **Target Hardware ID:** `USB\VID_0D8C&PID_0270&MI_00` (`REV_0104`). Function `MI_03` (HID `03/00/00`, `EP 0x84`) remains untouched on inbox `HidUsb.sys`.
- **Verified UAC2 Endpoints & Topology:**
  - `IF 0` (AC): Interrupt IN `EP 0x8F` (`mps=6`, `bInterval=4`), Clock Sources `CS 0x0D` (Playback, `bmAttr=0x07` SOF-synced) and `CS 0x0F` (Capture, `bmAttr=0x03` free-running), `IT 0x01`/`0x03`, `OT 0x05`/`0x07`, `FU 0x09`/`0x0B`/`0x11`, `MIXER 0x12`.
  - `IF 1` (Playback AS): `Alt 2` 24-bit packed (`bSubslotSize=3`, `bBitResolution=24`), `EP 0x03` Isoch OUT **Synchronous** (`bmAttr=0x0D`), **no feedback endpoint**, `wMaxPacketSize=156`, `bInterval=1`.
  - `IF 2` (Capture AS): `Alt 2` 24-bit packed (`bSubslotSize=3`, `bBitResolution=24`), `EP 0x81` Isoch IN **Asynchronous** (`bmAttr=0x05`), `wMaxPacketSize=156`, `bInterval=1`.
- **Windows 8.1 x64 Kernel ABI Floor:** Pure **WDM + PortCls** compiled with `NTDDI_WINBLUE` / `_WIN32_WINNT=0x0603` (x64 only); **zero KMDF dependency**, **no `ExAllocatePool2`** (use `ExAllocatePoolWithTag` + `NonPagedPoolNx` + `ExInitializeDriverRuntime(DrvRtPoolNxOptIn)`), **no Win10-only WaveRT packet interfaces** (use cyclic `IMiniportWaveRTStreamNotification`), and **zero floating-point operations in kernel-mode `DISPATCH_LEVEL` / DPC paths**.
- **ASIO & Pro Tools 12.5 Requirements:** Dual-arch COM DLLs (`ds_orca_asio64.dll` x64 + `ds_orca_asio32.dll` x86), 2-in/2-out `ASIOSTInt32LSB` (MSB-aligned 24-bit), power-of-two buffer sizes `64, 128, 256, 512, 1024, 2048` (default `256`, `HKCU\Software\DS-ORCA-MK3\ASIO`), MMCSS `"Pro Audio"`, `getLatencies()`, `outputReady()`, `kAsioResetRequest`, minimal Win32 dialog in `controlPanel()`, and WOW64-safe fixed-width IOCTL structs (`uint64_t` handles/addresses).
- **Offline Deployment & VM-First Rule:** Bare-metal Windows 11 stays clean (no forced bare-metal Test-Signing or Driver Verifier); kernel testing runs inside the VMware Windows 8.1 x64 VM first. Output bundle (`dist/ds-orca-mk3-driver/`) uses SHA-256 `DS-ORCA MK3 Test Root`, `Inf2Cat /os:6_3_X64,10_X64`, Windows 8.1-compatible `pnputil -i -a` / `pnputil -f -d`, and requires zero internet access.

---

## Review Focus

1. **DAW crashes / `TerminateProcess` while ASIO shared buffers are mapped and streaming:** `IRP_MJ_CLEANUP` must unmap user-mode MDLs in the closing process context, release the `KEVENT`, deactivate the ASIO slot without interrupting active WaveRT playback/capture, and permit clean subsequent `ASIOInit` with zero BSOD or leak. *(Pinned in Task 5 & Task 8)*
2. **USB surprise removal mid-stream (both ASIO and WaveRT active):** Must cancel and drain all in-flight URBs via `EX_RUNDOWN_REF` + `IoCancelIrp`, unblock the ASIO worker thread so `ASIOStop`/`ASIODisposeBuffers` cannot deadlock, and recover on replug. *(Pinned in Task 3, Task 5 & Task 8)*
3. **Dual-clock drift (`CS 0x0D` SOF-synced OUT vs. `CS 0x0F` free-running IN) during long full-duplex runs:** Capture drift-compensated FIFO must absorb +/- crystal skew smoothly without overrun/underrun lockups and never split 6-byte stereo frames. *(Pinned in Task 2 & Task 3)*
4. **WOW64 32-bit ASIO client (`ds_orca_asio32.dll`) calling 64-bit `ds_orca_uac2.sys` + Pro Tools 12.5 call sequence quirks:** Fixed-width `uint64_t` IOCTL structs, valid `getLatencies()` responses both before and after `createBuffers()`, `outputReady()`, and `kAsioResetRequest` when buffer size changes inside `controlPanel()`. *(Pinned in Task 2, Task 5 & Task 6)*
5. **Windows 8.1 x64 kernel ABI & airgapped `pnputil` incompatibilities:** Automated PE import table audit rejecting any symbol absent from Windows 8.1 x64 (`ExAllocatePool2`, `WdfVersionBind`, etc.), `Inf2Cat /os:6_3_X64,10_X64`, and Windows 8.1-valid `pnputil -i -a` in `install.bat`. *(Pinned in Task 3 & Task 7)*

---

## File Structure

- `shared/dsorca_ioctl.h` — Shared user/kernel ABI: `GUID_DEVINTERFACE_DSORCA_ASIO`, IOCTL codes (`0x800`–`0x806`), fixed-width WOW64-safe request/response structs, and `DSORCA_SHARED_HEADER` double-buffer layout.
- `core/uac2_desc.h`, `core/uac2_desc.c` — Pure C11 UAC2 descriptor parser locating `IF 0/1/2`, `CS 0x0D`/`0x0F`, `FU 0x09`/`0x0B`/`0x11`, `MIXER 0x12`, `EP 0x03`/`0x81`, and `Alt 1`/`Alt 2` format parameters.
- `core/cadence.h`, `core/cadence.c` — Pure C11 integer Bresenham microframe cadence accumulator (`44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz` at 8000 µframes/sec).
- `core/pcm24.h`, `core/pcm24.c` — Pure C11 bit-exact 24-bit packed stereo ↔ `int32_t` MSB-aligned PCM packing/unpacking and saturating `int32_t` addition.
- `core/mixer_src.h`, `core/mixer_src.c` — Pure C11 integer-only lock-free Q32 linear/Hermite sample-rate converter, WaveRT+ASIO saturating mixer, and stereo-atomic drift-compensated capture FIFO.
- `driver/driver.h` — Driver extension types (`DSORCA_DEVICE_EXT`, `DSORCA_USB_ENGINE`, `DSORCA_ASIO_SLOT`, `DSORCA_WAVERT_SLOT`), mixer hook signatures, and memory pool tag.
- `driver/usb_uac2.c`, `driver/usb_isoch.c` — WDM UAC2 control transfers (`CS 0x0D`/`0x0F` rate `RANGE`/`CUR`/`CLK_VALID`, `FU` mute/vol, `Alt 2` interface selection) and High-Speed isochronous URB ring engine with `EX_RUNDOWN_REF` cancellation drain.
- `driver/adapter.cpp`, `driver/wavert.cpp`, `driver/topology.cpp` — Pure-WDM PortCls entry (`DriverEntry`, `AddDevice`, PnP/Power), cyclic `IMiniportWaveRTStreamNotification` Render/Capture streams, and minimal Topology filter.
- `driver/asio_iface.cpp` — Custom PnP device interface, IOCTL handlers, `MmMapLockedPagesSpecifyCache(UserMode)` + `KEVENT` binding, ASIO clock priority, and defensive `IRP_MJ_CLEANUP` teardown.
- `driver/ds_orca_uac2.vcxproj` — WDK MSBuild project (`NTDDI_WINBLUE`, x64, `POOL_NX_OPTIN=1`, pure WDM + `portcls.lib` + `usbd.lib`).
- `asio/iasio_clean.h` — Binary-compatible COM `IASIO` interface & structs matching Steinberg ASIO 2.3 vtable ABI.
- `asio/ds_orca_asio.cpp`, `asio/control_panel.cpp`, `asio/control_panel.rc`, `asio/ds_orca_asio.def`, `asio/ds_orca_asio.vcxproj` — Dual-arch (`x64`/`x86`) COM server, MMCSS `"Pro Audio"` thread, registry persistence, and minimal Win32 control panel.
- `pkg/ds_orca_uac2.inf`, `pkg/install.bat`, `pkg/uninstall.bat` — Windows 8.1/10/11 INF (`USB\VID_0D8C&PID_0270&MI_00`) and airgapped offline install/uninstall scripts.
- `tools/uac2_probe.py`, `tools/check_win81_imports.py`, `scripts/build_dist.ps1` — Hardware UAC2 recon script, static PE import checker against Windows 8.1 x64 exports, and packaging/signing script.
- `tests/test_core.c`, `tests/asio_host_test.cpp`, `tests/vm_verify.ps1` — Host unit test suite, x64/x86 ASIO compliance test host, and VMware Windows 8.1 VM automated verification script.
- `docs/hardware-recon.md`, `docs/verification-report.md` — Empirical hardware probe log and final VM + Mac mini verification record.

---

### Task 1: Toolchain Provisioning & Pre-Kernel Hardware Recon

**Files:**
- Create: `tools/uac2_probe.py`
- Create: `docs/hardware-recon.md`

**Interfaces:**
- Produces: Verified build environment (`cl.exe`, `msbuild.exe`, WDK 10 headers/libs including `portcls.h`, `usbdlib.h`, `inf2cat.exe`, `signtool.exe`) and empirical hardware report `docs/hardware-recon.md` listing supported rates on `CS 0x0D`/`CS 0x0F`, `CLK_VALID` behavior, dual-clock drift measurement, and `FU 0x09`/`0x0B`/`0x11` ranges.

- [ ] **Step 1: Verify or provision Visual Studio C++ Build Tools + Windows Driver Kit (WDK 10) + Windows SDK on the dev host**

Check installed kits; if missing, install Visual Studio 2022 Build Tools (Desktop C++ x64/x86, Spectre-mitigated libs if prompted, Windows 11/10 SDK) and matching WDK 10 (e.g. via `winget` or official VS/WDK installers) without enabling bare-metal Test-Signing.
Verify: Run `"$env:ProgramFiles(x86)\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath` and check `Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\Include\*\km\portcls.h'` + `inf2cat.exe` + `signtool.exe`.
Expected: All three tools and `km\portcls.h` resolve on disk.

- [ ] **Step 2: Write `tools/uac2_probe.py` failing-input self-check / descriptor probe**

Write `tools/uac2_probe.py` using `ctypes` + Windows SetupAPI/WinUSB/MMDevApi/WASAPI loopback/USB Hub IOCTLs to:
1. Validate parsing of the live `USB\VID_0D8C&PID_0270` configuration descriptor (421 bytes) and verify `IF 0`–`IF 3` match expected endpoints.
2. Probe Windows `usbaudio2.sys` / WASAPI `IsFormatSupported` across `44100, 48000, 88200, 96000, 176400, 192000` Hz (16-bit & 24-bit/32-bit container) and inspect `KSPROPERTY_AUDIO_*` / `usbaudio2` capabilities via `DeviceIoControl` or inside the Windows 10/8.1 VM via WinUSB control transfers (`GET_RANGE` / `GET_CUR` on `CS 0x0D` and `CS 0x0F`, `FU 0x09`/`0x0B`/`0x11`, `MIXER 0x12`) plus measure full-duplex sample drift over 60 seconds.

- [ ] **Step 3: Run `tools/uac2_probe.py` against the attached DS-ORCA MK3 and record findings in `docs/hardware-recon.md`**

Run: `python tools/uac2_probe.py --report docs/hardware-recon.md`
Expected: Exit code 0; `docs/hardware-recon.md` records exact supported sample-rate list for `CS 0x0D` and `CS 0x0F`, observed rate-switch settle latency, `FU 0x09`/`0x0B` dB ranges, and whether Capture `CS 0x0F` drifts against Playback `CS 0x0D` over 60s.

- [ ] **Step 4: Commit recon tool and hardware report**

```bash
git add tools/uac2_probe.py docs/hardware-recon.md
git commit -m "docs: add DS-ORCA MK3 UAC2 hardware recon probe and findings"
```

---

### Task 2: Shared WOW64-Safe IOCTL ABI & Pure C11 DSP/UAC2 Core

**Files:**
- Create: `shared/dsorca_ioctl.h`
- Create: `core/uac2_desc.h`, `core/uac2_desc.c`
- Create: `core/cadence.h`, `core/cadence.c`
- Create: `core/pcm24.h`, `core/pcm24.c`
- Create: `core/mixer_src.h`, `core/mixer_src.c`
- Test: `tests/test_core.c`

**Interfaces:**
- Produces in `shared/dsorca_ioctl.h`:
  - `GUID_DEVINTERFACE_DSORCA_ASIO` (`{7A4E2C11-9B3D-4E8A-A15C-3D8F206B9E41}`)
  - `IOCTL_DSORCA_GET_CAPS`, `IOCTL_DSORCA_SET_SAMPLE_RATE`, `IOCTL_DSORCA_PREPARE_BUFFERS`, `IOCTL_DSORCA_START`, `IOCTL_DSORCA_STOP`, `IOCTL_DSORCA_RELEASE_BUFFERS`, `IOCTL_DSORCA_GET_STATUS`
  - Fixed-width structs `DSORCA_CAPS`, `DSORCA_SET_RATE_REQ`, `DSORCA_PREPARE_REQ`, `DSORCA_PREPARE_RESP`, `DSORCA_SHARED_HEADER` (32-byte fields + `uint32_t reserved[8]` padded to 64 bytes, followed by 8 contiguous channel-half planes: `in[0][0..1]`, `in[1][0..1]`, `out[0][0..1]`, `out[1][0..1]`), `DSORCA_STATUS`
- Produces in `core/uac2_desc.h`:
  - `bool dsorca_parse_uac2_config(const uint8_t* cfg, size_t cfg_len, DSORCA_UAC2_DESC* out_desc);`
- Produces in `core/cadence.h`:
  - `void dsorca_cadence_init(DSORCA_CADENCE* c, uint32_t sample_rate);`
  - `uint32_t dsorca_cadence_next_uframe_frames(DSORCA_CADENCE* c);`
- Produces in `core/pcm24.h`:
  - `void dsorca_pack_stereo_s32_to_s24(const int32_t* left, const int32_t* right, size_t frames, uint8_t* dst_packed24);`
  - `void dsorca_unpack_stereo_s24_to_s32(const uint8_t* src_packed24, size_t frames, int32_t* left, int32_t* right);`
  - `void dsorca_pack_interleaved_s32_to_s24(const int32_t* src_interleaved_s32, size_t frames, uint8_t* dst_packed24);`
  - `void dsorca_unpack_interleaved_s24_to_s32(const uint8_t* src_packed24, size_t frames, int32_t* dst_interleaved_s32);`
  - `int32_t dsorca_sat_add_s32(int32_t a, int32_t b);`
- Produces in `core/mixer_src.h`:
  - `void dsorca_src_init(DSORCA_SRC_STATE* st, uint32_t in_rate, uint32_t out_rate);`
  - `size_t dsorca_src_process_interleaved_s32(DSORCA_SRC_STATE* st, const int32_t* in_frames, size_t in_count, size_t* in_consumed, int32_t* out_frames, size_t out_max);`
  - `void dsorca_mix_render_planes(const int32_t* asio_l, const int32_t* asio_r, const int32_t* wdm_interleaved, size_t frames, int32_t* out_interleaved);`
  - `void dsorca_fifo_init(DSORCA_DRIFT_FIFO* f, int32_t* backing_storage, size_t capacity_frames);`
  - `void dsorca_fifo_push(DSORCA_DRIFT_FIFO* f, const int32_t* interleaved_frames, size_t frame_count);`
  - `size_t dsorca_fifo_pop_resampled(DSORCA_DRIFT_FIFO* f, int32_t* out_interleaved, size_t requested_frames);`

- [ ] **Step 1: Write failing unit test suite `tests/test_core.c`**

Include assertions covering all five modules and Review Focus #3/#4:
1. `test_ioctl_abi_sizes`: Assert `sizeof(DSORCA_SET_RATE_REQ) == 4`, `sizeof(DSORCA_PREPARE_REQ) == 16`, `sizeof(DSORCA_PREPARE_RESP) == 24`, `sizeof(DSORCA_SHARED_HEADER) == 64`, `sizeof(DSORCA_STATUS) == 32`, `sizeof(DSORCA_CAPS) == 68` (compiles cleanly under both x64 and x86 MSVC).
2. `test_uac2_parser_live_blob`: Parse the exact 421-byte DS-ORCA MK3 configuration hex blob; assert `clk_playback_id == 13`, `clk_playback_attr == 0x07`, `clk_capture_id == 15`, `clk_capture_attr == 0x03`, `fu_playback_id == 9`, `fu_capture_id == 11`, `pb_iface == 1`, `pb_ep == 0x03`, `pb_mps24 == 156`, `cap_iface == 2`, `cap_ep == 0x81`, `cap_mps24 == 156`; also test truncated/corrupt descriptor returns `false`.
3. `test_cadence_zero_drift`: Run `dsorca_cadence_next_uframe_frames` for `80000` microframes (10 seconds) at `44100`, `48000`, `88200`, `96000`, `176400`, `192000`; assert exact frame sum `== sample_rate * 10` and every microframe `<= 24` frames.
4. `test_pcm24_roundtrip_and_sat`: Pack/unpack extreme 24-bit signed values (`0x7FFFFF00`, `0x80000000`, `0x12345600`) across planar and interleaved APIs and assert zero low-byte garbage leaks; assert `dsorca_sat_add_s32(INT32_MAX, 1000) == INT32_MAX` and `dsorca_sat_add_s32(INT32_MIN, -1000) == INT32_MIN`.
5. `test_src_and_mix_rates`: Resample a 1 kHz integer sine wave at `48000 -> 44100`, `44100 -> 96000`, and `48000 -> 192000`; assert output sample count matches exact target ratio within +/-1 frame, zero clipping, and `dsorca_mix_render_planes` sums ASIO + WDM cleanly with saturation.
6. `test_drift_fifo_clock_skew`: Feed capture FIFO at `+150 ppm` and `-150 ppm` skew relative to pop rate for 60 simulated seconds; assert `fill_frames` remains bounded inside `[capacity/4, 3*capacity/4]` and L/R stereo alignment marker `((L ^ 0x5A5A5A00) == R)` never desynchronizes across any slip/drop.

- [ ] **Step 2: Run test build to verify it fails**

Run (from VS x64/x86 Native Tools or `vcvarsall` shell): `cl /nologo /W4 /WX /I. tests/test_core.c`
Expected: FAIL because `shared/dsorca_ioctl.h` and `core/*.h` do not exist yet.

- [ ] **Step 3: Implement `shared/dsorca_ioctl.h` and `core/*.h` / `core/*.c` with zero CRT/float dependencies**

Keep `core/*.c` strictly C11 integer-only (no `malloc`, no `float`/`double`, no Windows headers other than `<stdint.h>`/`<stdbool.h>`/`<stddef.h>`) so the exact same `.c` files compile directly into kernel-mode `ds_orca_uac2.sys` and user-mode tests. Implement `dsorca_cadence_next_uframe_frames` via exact Bresenham modulo (`(accum + sample_rate) / 8000`), `dsorca_src_process_interleaved_s32` via Q32 fixed-point linear/Hermite interpolation (`step_q32 = ((uint64_t)in_rate << 32) / out_rate`), and `dsorca_fifo_pop_resampled` via bounded watermark slip/dup of whole stereo pairs.

- [ ] **Step 4: Compile and run `tests/test_core.c` on BOTH x64 and x86 targets**

Run x64: `cl /nologo /W4 /WX /I. /Fe:build\test_core64.exe tests\test_core.c core\uac2_desc.c core\cadence.c core\pcm24.c core\mixer_src.c && build\test_core64.exe`
Run x86: `cl /nologo /W4 /WX /I. /Fe:build\test_core32.exe tests\test_core.c core\uac2_desc.c core\cadence.c core\pcm24.c core\mixer_src.c && build\test_core32.exe`
Expected: Both x64 and x86 executables exit 0 with all 6 tests printing `PASS`.

- [ ] **Step 5: Commit shared ABI and core DSP modules**

```bash
git add shared/dsorca_ioctl.h core/ tests/test_core.c
git commit -m "feat: add WOW64-safe IOCTL ABI and pure C11 UAC2/DSP core"
```

---

### Task 3: Pure WDM USB 2.0 UAC2 Control & High-Speed Isochronous Engine

**Files:**
- Create: `tools/check_win81_imports.py`
- Create: `driver/driver.h`
- Create: `driver/usb_uac2.c`
- Create: `driver/usb_isoch.c`
- Create: `driver/ds_orca_uac2.vcxproj`

**Interfaces:**
- Consumes: `core/uac2_desc.h`, `core/cadence.h`, `core/pcm24.h`.
- Produces in `driver/driver.h` & `driver/usb_*.c`:
  - `#define DSORCA_POOL_TAG 'acrO'`
  - `typedef VOID (*PFN_DSORCA_MIXER_PULL_OUT)(_In_ PVOID Context, _Out_writes_(Frames * 2) INT32* OutInterleavedFrames, _In_ ULONG Frames);`
  - `typedef VOID (*PFN_DSORCA_MIXER_PUSH_IN)(_In_ PVOID Context, _In_reads_(Frames * 2) const INT32* InInterleavedFrames, _In_ ULONG Frames);`
  - `NTSTATUS DsOrcaUsbInit(_In_ PDEVICE_OBJECT Pdo, _In_ PDEVICE_OBJECT LowerDo, _Out_ PDSORCA_USB_ENGINE Engine);`
  - `NTSTATUS DsOrcaUsbStart(_Inout_ PDSORCA_USB_ENGINE Engine, _In_opt_ PFN_DSORCA_MIXER_PULL_OUT PullCb, _In_opt_ PFN_DSORCA_MIXER_PUSH_IN PushCb, _In_opt_ PVOID MixerContext);`
  - `VOID DsOrcaUsbStopAndDrain(_Inout_ PDSORCA_USB_ENGINE Engine);`
  - `NTSTATUS DsOrcaUsbAcquireStream(_Inout_ PDSORCA_USB_ENGINE Engine, _In_ ULONG RequestedRate, _In_ BOOLEAN IsAsio);`
  - `VOID DsOrcaUsbReleaseStream(_Inout_ PDSORCA_USB_ENGINE Engine, _In_ BOOLEAN IsAsio);`
  - `NTSTATUS DsOrcaUsbSetSampleRate(_Inout_ PDSORCA_USB_ENGINE Engine, _In_ ULONG SampleRate);`
  - `NTSTATUS DsOrcaUsbSetFeatureControl(_Inout_ PDSORCA_USB_ENGINE Engine, _In_ UCHAR UnitId, _In_ UCHAR ControlSelector, _In_ UCHAR Channel, _Inout_updates_bytes_(Length) PVOID Buffer, _In_ USHORT Length, _In_ BOOLEAN Set);`
- Produces in `tools/check_win81_imports.py`:
  - PE import table validator checking `.sys` against disallowed post-Windows 8.1 / KMDF symbols (`ExAllocatePool2`, `ExAllocatePool3`, `WdfVersionBind`, `WdfVersionUnbind`, etc.).

- [ ] **Step 1: Write `tools/check_win81_imports.py` and verify it fails on forbidden Win10-only kernel APIs**

Parse PE import directory (Pure Python `struct` or `dumpbin /imports` wrapper) and reject any import in a forbidden set (`ExAllocatePool2`, `ExAllocatePool3`, `WdfVersionBind`, `PcRegisterSubdevice` is allowed; `PcCreateSubdeviceDescriptor` etc. allowed, post-Win8.1 `IoGetActivityIdIrp`, `KeQueryUnbiasedInterruptTimePrecise` etc. rejected) plus verify OS subsystem major/minor `<= 6.3`. Include `--self-test` mode that injects synthetic `ExAllocatePool2` and asserts exit code 1.
Run: `python tools/check_win81_imports.py --self-test`
Expected: Self-test confirms synthetic Win10-only symbol fails and valid Win8.1 table passes (exit 0 on `--self-test`).

- [ ] **Step 2: Write `driver/driver.h`, `driver/usb_uac2.c`, `driver/usb_isoch.c`, and `driver/ds_orca_uac2.vcxproj`**

Key requirements:
- `ds_orca_uac2.vcxproj`: Target `Windows8.1` (`_WIN32_WINNT=0x0603`, `NTDDI_VERSION=NTDDI_WINBLUE`), Platform `x64`, `DriverType=WDM`, `POOL_NX_OPTIN=1`, link `portcls.lib`, `usbd.lib`, `ntoskrnl.lib`, `hal.lib`, zero KMDF.
- `usb_uac2.c`: Fetch full USB config descriptor via `URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE`, parse via `dsorca_parse_uac2_config`, query `RANGE` on `CS 0x0D`/`CS 0x0F` to populate supported rates (`44100..192000`), select `IF 1 Alt 2` and `IF 2 Alt 2` using `USBD_CreateConfigurationRequestEx` / `URB_FUNCTION_SELECT_INTERFACE`, set clock rate on both `CS 0x0D` and `CS 0x0F` and poll `CLK_VALID` up to 50 ms, and wrap feature control `GET_CUR`/`SET_CUR`/`GET_RANGE` for `FU 0x09`/`FU 0x0B`.
- `usb_isoch.c`: Maintain `DSORCA_URB_RING_DEPTH` (6) High-Speed isochronous URBs per pipe (`EP 0x03` OUT and `EP 0x81` IN), 8 microframes (`1 ms`) per URB, non-paged buffers allocated via `ExAllocatePoolWithTag(NonPagedPoolNx, ..., DSORCA_POOL_TAG)`. OUT completion uses `dsorca_cadence_next_uframe_frames`, pulls frames via `PullCb`, and packs 24-bit via `dsorca_pack_interleaved_s32_to_s24`. IN completion unpacks valid microframe packets (`Packet[i].Length`) via `dsorca_unpack_interleaved_s24_to_s32` and pushes to `PushCb`. Protect all URB submissions/completions with `ExAcquireRundownProtection` / `ExReleaseRundownProtection`; `DsOrcaUsbStopAndDrain` signals stop, runs `ExWaitForRundownProtectionRelease`, calls `IoCancelIrp` on any pending IRPs, waits on completion event, and switches interfaces back to `Alt 0`.

- [ ] **Step 3: Build driver target (with temporary minimal `DriverEntry` stub if needed for Task 3 compile gate) and run `check_win81_imports.py`**

Note: Keep a minimal `driver/stub_entry.c` only if `adapter.cpp` isn't added yet—or better, build the `.lib`/`.sys` in MSBuild and verify clean zero-warning `/W4 /WX` build + static Win 8.1 PE import verification.
Run: `msbuild driver\ds_orca_uac2.vcxproj /p:Configuration=Release /p:Platform=x64 && python tools\check_win81_imports.py build\x64\Release\ds_orca_uac2.sys`
Expected: Build succeeds with 0 errors/warnings and `check_win81_imports.py` outputs `PASS: all imports compatible with Windows 8.1 x64`.

- [ ] **Step 4: Commit USB UAC2/isoch engine and Win 8.1 import checker**

```bash
git add tools/check_win81_imports.py driver/driver.h driver/usb_uac2.c driver/usb_isoch.c driver/ds_orca_uac2.vcxproj
git commit -m "feat: add pure WDM USB UAC2 control and high-speed isoch engine"
```

---

### Task 4: PortCls Cyclic WaveRT & Topology Miniports + Multi-Client Mixer

**Files:**
- Modify: `driver/driver.h` (add `DSORCA_ENGINE_MIXER`, `DSORCA_WAVERT_SLOT`, `DSORCA_ASIO_SLOT`)
- Create: `driver/adapter.cpp`
- Create: `driver/wavert.cpp`
- Create: `driver/topology.cpp`
- Modify: `driver/ds_orca_uac2.vcxproj` (remove any temporary stub, add `.cpp` files & `core/mixer_src.c`)

**Interfaces:**
- Consumes: `DSORCA_USB_ENGINE` APIs from Task 3 + `core/mixer_src.h` (`dsorca_src_*`, `dsorca_mix_render_planes`, `dsorca_fifo_*`).
- Produces:
  - `DriverEntry`, `DsOrcaAddDevice`, `DsOrcaStartDevice`, `DsOrcaPnpDispatch`, `DsOrcaPowerDispatch` in `driver/adapter.cpp`
  - `CreateMiniportWaveRT_DsOrca(...)`, `DsOrcaWaveRtNotifyPosition(...)` in `driver/wavert.cpp`
  - `CreateMiniportTopology_DsOrca(...)` in `driver/topology.cpp`
  - Kernel mixer lock-free state inside `DSORCA_ENGINE_MIXER` (`asio_slot`, `wavert_render`, `wavert_capture`, `render_src`, `capture_src`, `capture_fifo`) with `DsOrcaMixerPullRenderFrames` and `DsOrcaMixerPushCaptureFrames` passed into `DsOrcaUsbStart`.

- [ ] **Step 1: Define PortCls WaveRT & Topology descriptor/miniport contracts in `driver/driver.h` and implement `driver/adapter.cpp`**

Implement `DriverEntry` (`ExInitializeDriverRuntime(DrvRtPoolNxOptIn)`, `PcInitializeAdapterDriver`, intercepting `IRP_MJ_PNP`, `IRP_MJ_POWER`, `IRP_MJ_CREATE`, `IRP_MJ_CLEANUP`, `IRP_MJ_CLOSE`, `IRP_MJ_DEVICE_CONTROL` so PortCls handles audio KS IRPs while our custom `GUID_DEVINTERFACE_DSORCA_ASIO` device interface IRPs route cleanly to `asio_iface.cpp`). On `IRP_MN_START_DEVICE`, initialize `DSORCA_USB_ENGINE`, register both Topology and WaveRT subdevices (`KSCATEGORY_AUDIO`, `KSCATEGORY_RENDER`, `KSCATEGORY_CAPTURE`) connected via `PcRegisterPhysicalConnection`, and enable `GUID_DEVINTERFACE_DSORCA_ASIO`. On `IRP_MN_SURPRISE_REMOVAL` / `IRP_MN_REMOVE_DEVICE` / `D0->Dx`, call `DsOrcaUsbStopAndDrain` and notify ASIO disconnect.

- [ ] **Step 2: Implement cyclic `IMiniportWaveRT` / `IMiniportWaveRTStreamNotification` in `driver/wavert.cpp` and `IMiniportTopology` in `driver/topology.cpp`**

- `wavert.cpp`: Support 2ch stereo 24-bit/32-bit `WAVEFORMATEXTENSIBLE` at `44100, 48000, 88200, 96000, 176400, 192000` Hz (checked against `Engine->SupportedRates`). Implement `AllocateAudioBuffer` via `PortCls` MDL allocation (`AllocateContiguousPagesForMdl` / `AllocatePagesForMdl` + `MapTransfer` virtual kernel pointer), cyclic `GetPosition` driven directly by USB microframe completion counters, `SetState(KSSTATE_RUN/STOP)` calling `DsOrcaUsbAcquireStream(..., FALSE)` / `DsOrcaUsbReleaseStream(..., FALSE)`, and `RegisterNotificationEvent` signaling on buffer wraps.
- Mixer hooks: In `DsOrcaMixerPullRenderFrames`, pull active WaveRT render frames (resampling via `dsorca_src_process_interleaved_s32` if `wavert_rate != active_hw_rate`), mix with active ASIO output half-buffer via `dsorca_mix_render_planes` (or direct WaveRT-only if ASIO is inactive). In `DsOrcaMixerPushCaptureFrames`, push USB IN frames into `dsorca_fifo_push`, feed active ASIO input half-buffer, and feed active WaveRT capture cyclic ring (resampling via `capture_src` if `wavert_rate != active_hw_rate`).
- `topology.cpp`: Expose `Speakers` (`KSNODETYPE_SPEAKER`) and `Line` (`KSNODETYPE_LINE_CONNECTOR`) pins with Volume/Mute nodes forwarding `GET`/`SET` property requests to `FU 0x09` / `FU 0x0B` via `DsOrcaUsbSetFeatureControl` (falling back to software gain/mute if hardware returns STALL).

- [ ] **Step 3: Build `ds_orca_uac2.sys` and verify Win 8.1 PE import compatibility**

Run: `msbuild driver\ds_orca_uac2.vcxproj /p:Configuration=Release /p:Platform=x64 && python tools\check_win81_imports.py build\x64\Release\ds_orca_uac2.sys`
Expected: Zero compiler/linker errors or warnings (`/W4 /WX`), and `check_win81_imports.py` exits 0 (`PASS`).

- [ ] **Step 4: Commit PortCls WaveRT/Topology and multi-client kernel mixer**

```bash
git add driver/driver.h driver/adapter.cpp driver/wavert.cpp driver/topology.cpp driver/ds_orca_uac2.vcxproj
git commit -m "feat: implement PortCls cyclic WaveRT, topology, and kernel mixer"
```

---

### Task 5: Private Kernel↔ASIO IOCTL & Shared-Memory Double-Buffer Bridge

**Files:**
- Create: `driver/asio_iface.cpp`
- Modify: `driver/adapter.cpp` (wire ASIO create/cleanup/close/ioctl dispatch for `FileObject` opened against ASIO reference string / interface)
- Modify: `driver/ds_orca_uac2.vcxproj`

**Interfaces:**
- Consumes: `shared/dsorca_ioctl.h`, `DSORCA_USB_ENGINE` & `DSORCA_ENGINE_MIXER` (`driver/driver.h`).
- Produces:
  - `NTSTATUS DsOrcaAsioInit(_Inout_ PDSORCA_DEVICE_EXT DevExt);`
  - `NTSTATUS DsOrcaAsioHandleCreate(_Inout_ PDSORCA_DEVICE_EXT DevExt, _In_ PIRP Irp);`
  - `NTSTATUS DsOrcaAsioHandleCleanup(_Inout_ PDSORCA_DEVICE_EXT DevExt, _In_ PIRP Irp);`
  - `NTSTATUS DsOrcaAsioHandleIoctl(_Inout_ PDSORCA_DEVICE_EXT DevExt, _In_ PIRP Irp);`
  - `VOID DsOrcaAsioNotifySurpriseRemoval(_Inout_ PDSORCA_DEVICE_EXT DevExt);`

- [ ] **Step 1: Implement `driver/asio_iface.cpp` supporting single-active-client ownership, WOW64-safe MDL mapping, and event signaling**

- Route `CreateFileW` opens containing `\asio` reference string (`IoRegisterDeviceInterface(..., L"asio", &DevExt->AsioInterfaceSymLink)`) directly to `DsOrcaAsioHandleCreate`, bypassing PortCls for that `FileObject` (leaving `FsContext` tagged as ASIO client).
- Implement all 7 IOCTLs in `shared/dsorca_ioctl.h`:
  - `GET_CAPS`: Fill `DSORCA_CAPS` from `Engine->SupportedRates` and hardware latency constants.
  - `SET_SAMPLE_RATE`: Validate rate; switch clock via `DsOrcaUsbSetSampleRate` (reconfiguring WaveRT `render_src`/`capture_src` ratios seamlessly while keeping WaveRT running).
  - `PREPARE_BUFFERS`: Validate `buffer_samples` is power-of-two in `[64, 2048]`. Allocate locked kernel memory (`PAGE_SIZE`-aligned header + 8 channel-half planes) via `ExAllocatePoolWithTag(NonPagedPoolNx, ...)`, build MDL (`IoAllocateMdl` + `MmBuildMdlForNonPagedPool`), map into calling process user space via `MmMapLockedPagesSpecifyCache(..., UserMode, MmCached, ...)` inside `__try/__except`, reference `KEVENT` via `ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)req->event_handle, EVENT_MODIFY_STATE, *ExEventObjectType, UserMode, ...)`, and record owning `PEPROCESS`.
  - `START` / `STOP` / `RELEASE_BUFFERS` / `GET_STATUS`: Acquire/release USB streaming with `IsAsio=TRUE`, set `DSORCA_SHARED_HEADER` (`active_buffer_index`, `sample_position`, `qpc_timestamp`, `device_alive`), and pulse `KEVENT` at each half-buffer transition from the mixer DPC/completion path.
- **Review Focus #1 & #2 safety:** In `DsOrcaAsioHandleCleanup` (triggered automatically on handle close or `TerminateProcess`!), stop ASIO streaming, `DsOrcaUsbReleaseStream(..., TRUE)` (leaving any active WaveRT stream running uninterrupted), call `MmUnmapLockedPages` in the closing process context, free the MDL & pool buffer, and `ObDereferenceObject` the `KEVENT` (`IRP_MJ_CLOSE` for the tagged `FileObject` simply completes `STATUS_SUCCESS`). In `DsOrcaAsioNotifySurpriseRemoval`, set `shared_hdr->device_alive = 0`, signal the `KEVENT` once so any waiting user-mode ASIO thread wakes immediately without hanging, and fail subsequent IOCTLs with `STATUS_DEVICE_REMOVED`.

- [ ] **Step 2: Build `ds_orca_uac2.sys` and run static Win 8.1 PE import verification**

Run: `msbuild driver\ds_orca_uac2.vcxproj /p:Configuration=Release /p:Platform=x64 && python tools\check_win81_imports.py build\x64\Release\ds_orca_uac2.sys`
Expected: Build succeeds with 0 errors/warnings; `check_win81_imports.py` outputs `PASS`.

- [ ] **Step 3: Commit kernel↔ASIO IOCTL & shared-memory bridge**

```bash
git add driver/asio_iface.cpp driver/adapter.cpp driver/ds_orca_uac2.vcxproj
git commit -m "feat: add WOW64-safe kernel ASIO IOCTL and MDL shared-memory bridge"
```

---

### Task 6: User-Mode ASIO 2.3 COM DLLs (`x64` & `x86`) & Automated ASIO Compliance Test Host

**Files:**
- Create: `asio/iasio_clean.h`
- Create: `asio/ds_orca_asio.cpp`
- Create: `asio/control_panel.cpp`, `asio/control_panel.rc`
- Create: `asio/ds_orca_asio.def`, `asio/ds_orca_asio.vcxproj`
- Test: `tests/asio_host_test.cpp`

**Interfaces:**
- Consumes: `shared/dsorca_ioctl.h` (`GUID_DEVINTERFACE_DSORCA_ASIO`, IOCTL codes, `DSORCA_SHARED_HEADER`, channel-half plane offsets).
- Produces:
  - `ds_orca_asio64.dll` (x64) and `ds_orca_asio32.dll` (x86) exporting `DllGetClassObject`, `DllCanUnloadNow`, `DllRegisterServer`, `DllUnregisterServer`.
  - COM CLSID `{4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}` registered under `HKLM\SOFTWARE\ASIO\DS-ORCA MK3` (`x64` & `WOW6432Node` `x86`), Driver Name `"DS-ORCA MK3"`.
  - Settings persistence under `HKCU\Software\DS-ORCA-MK3\ASIO` (`BufferSamples` DWORD, default `256`).
  - `tests/asio_host_test.exe` (compiled x64 & x86) verifying COM class factory, vtable order, offline/no-device graceful failure, and full live Pro Tools 12.5 sequence when driver is loaded.

- [ ] **Step 1: Write failing ASIO compliance & vtable test host `tests/asio_host_test.cpp`**

Tests two modes:
- `--unit` (runs offline without hardware): verifies `DllGetClassObject` exports, instantiates `IASIO` via `IClassFactory`, asserts exact COM/ASIO vtable slot count and `getDriverName` (`"DS-ORCA MK3"`), `getDriverVersion`, `init(NULL)` returns `ASIOFalse` cleanly without crashing when hardware isn't attached, `getErrorMessage` is non-empty, and `controlPanel()` dialog helper reads/writes `HKCU\Software\DS-ORCA-MK3\ASIO` buffer size (`64..2048` validation).
- `--live` (runs when driver is installed in VM/Mac mini): runs Pro Tools 12.5 call sequence—`init()`, `getChannels(2,2)`, `getSampleRate()`, `canSampleRate()` (`44100/48000/88200/96000/176400/192000`), **`getLatencies()` BEFORE `createBuffers()`** (Review Focus #4), `getBufferSize(64, 2048, preferred, -1)`, `createBuffers()`, `getChannelInfo()` (`ASIOSTInt32LSB`, `"DS-ORCA In 1/2"`, `"DS-ORCA Out 1/2"`), `getLatencies()` after `createBuffers()`, `start()`, waits for >= 50 `bufferSwitchTimeInfo` callbacks + calls `outputReady()`, verifies `ASIOTime` monotonically increases, triggers `controlPanel` buffer change -> verifies `kAsioResetRequest`, then `stop()`, `disposeBuffers()`.

- [ ] **Step 2: Run test host build to verify it fails**

Run: `cl /nologo /EHsc /W4 /WX /I. tests/asio_host_test.cpp ole32.lib`
Expected: FAIL because `asio/iasio_clean.h` does not exist yet.

- [ ] **Step 3: Implement `asio/iasio_clean.h`, `asio/ds_orca_asio.cpp`, `asio/control_panel.cpp`, `asio/control_panel.rc`, `asio/ds_orca_asio.def`, and `asio/ds_orca_asio.vcxproj`**

- Carefully verify `IASIO` virtual method table order matches Steinberg ASIO 2.3 exactly (`QueryInterface`, `AddRef`, `Release`, `init`, `getDriverName`, `getDriverVersion`, `getErrorMessage`, `start`, `stop`, `getChannels`, `getLatencies`, `getBufferSize`, `canSampleRate`, `getSampleRate`, `setSampleRate`, `getClockSources`, `setClockSource`, `getSamplePosition`, `getChannelInfo`, `createBuffers`, `disposeBuffers`, `controlPanel`, `future`, `outputReady`)—remember on x86/x64 Windows MSVC COM, `init..outputReady` follow `IUnknown`! Also verify `ASIOTime` / `ASIOBufferInfo` / `ASIOChannelInfo` / `ASIOCallbacks` field packing and calling conventions match Steinberg ASIO SDK.
- Worker thread opens device via `SetupDiGetClassDevsW` (`GUID_DEVINTERFACE_DSORCA_ASIO`, filtering for `\asio`), elevates via `AvSetMmThreadCharacteristicsW(L"Pro Audio", ...)`, waits on `KEVENT` (`WaitForSingleObject`), checks `shared_hdr->device_alive` (notifying host or exiting cleanly on disconnect), computes buffer half offsets, invokes `callbacks->bufferSwitchTimeInfo(&asioTime, activeIdx, ASIOTrue)`, and handles `outputReady()`.
- `controlPanel()` shows a compact Win32 dialog (`status`, `sample rate`, `buffer size combo: 64/128/256/512/1024/2048`, `in/out latency samples + ms`, `xrun count`), persists `BufferSamples` to `HKCU\Software\DS-ORCA-MK3\ASIO` on OK/Apply, and calls `callbacks->asioMessage(kAsioResetRequest, 0, nullptr, nullptr)` only if the selected buffer size actually changed while initialized (canceling leaves settings and stream untouched).

- [ ] **Step 4: Build both `x64` and `x86` ASIO DLLs + test hosts and run `--unit` tests**

Run:
```powershell
msbuild asio\ds_orca_asio.vcxproj /p:Configuration=Release /p:Platform=x64
msbuild asio\ds_orca_asio.vcxproj /p:Configuration=Release /p:Platform=x86
cl /nologo /EHsc /W4 /WX /I. /Iasio /Fe:build\asio_host_test64.exe tests\asio_host_test.cpp ole32.lib advapi32.lib
# Also build 32-bit test host from x86 tools env -> build\asio_host_test32.exe
build\asio_host_test64.exe --unit --dll build\x64\Release\ds_orca_asio64.dll
build\asio_host_test32.exe --unit --dll build\Win32\Release\ds_orca_asio32.dll
```
Expected: Both `ds_orca_asio64.dll` and `ds_orca_asio32.dll` compile cleanly and both `--unit` runs print `PASS`.

- [ ] **Step 5: Commit ASIO COM DLLs and compliance test host**

```bash
git add asio/ tests/asio_host_test.cpp
git commit -m "feat: add dual-arch ASIO 2.3 COM DLLs, control panel, and test host"
```

---

### Task 7: INF, Test-Signing, Static Win 8.1 Import Audit & Offline Airgapped Bundle

**Files:**
- Create: `pkg/ds_orca_uac2.inf`
- Create: `pkg/install.bat`
- Create: `pkg/uninstall.bat`
- Create: `scripts/build_dist.ps1`

**Interfaces:**
- Consumes: `build\x64\Release\ds_orca_uac2.sys`, `build\x64\Release\ds_orca_asio64.dll`, `build\Win32\Release\ds_orca_asio32.dll`, `tools\check_win81_imports.py`, `Inf2Cat.exe`, `SignTool.exe`.
- Produces: Complete self-contained offline deployment bundle in `dist/ds-orca-mk3-driver/` (`ds_orca_uac2.sys`, `ds_orca_uac2.inf`, `ds_orca_uac2.cat`, `ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `ds_orca_test_root.cer`, `install.bat`, `uninstall.bat`).

- [ ] **Step 1: Write `pkg/ds_orca_uac2.inf`, `pkg/install.bat`, and `pkg/uninstall.bat`**

- `ds_orca_uac2.inf`:
  - Class `MEDIA` (`{4d36e96c-e325-11ce-bfc1-08002be10318}`), `[Manufacturer]` with `%MfgName%=DsOrca,NTamd64`, binding strictly to `%DsOrca.DeviceDesc%=DsOrca_Install, USB\VID_0D8C&PID_0270&MI_00`.
  - Include `wdmaudio.inf` / `ks.inf` (`Needs=KS.Registration,WDMAUDIO.Registration`) and `AddReg` audio class registration + service `ds_orca_uac2` (`ServiceType=1`, `StartType=3`, `ErrorControl=1`).
  - `CatalogFile=ds_orca_uac2.cat`.
- `install.bat` (Windows 8.1+ compatible, zero `/add-driver /install` Win10-only flags—Review Focus #5):
  1. Check admin privileges (`net session >nul 2>&1`).
  2. Query `bcdedit /enum {current}` for `testsigning` and warn clearly if not `Yes`.
  3. Install `ds_orca_test_root.cer` offline into `Root` and `TrustedPublisher` via `certutil -addstore -f`.
  4. Install PnP driver using `pnputil -i -a "%~dp0ds_orca_uac2.inf"` (works on both Windows 8.1 and Windows 10/11!).
  5. Copy `ds_orca_asio64.dll` -> `%SystemRoot%\System32\` and run `regsvr32 /s "%SystemRoot%\System32\ds_orca_asio64.dll"`; copy `ds_orca_asio32.dll` -> `%SystemRoot%\SysWOW64\` and run `%SystemRoot%\SysWOW64\regsvr32.exe /s "%SystemRoot%\SysWOW64\ds_orca_asio32.dll"`.
- `uninstall.bat`: Unregister both x64 and x86 ASIO DLLs (`regsvr32 /u /s`), remove files, enumerate `pnputil -e` for `ds_orca_uac2.inf` OEM inf name, and delete via `pnputil -f -d <oemX.inf>`.

- [ ] **Step 2: Write `scripts/build_dist.ps1` and run full build + signing + verification**

`build_dist.ps1` must:
1. Build `ds_orca_uac2.sys` (x64), `ds_orca_asio64.dll` (x64), `ds_orca_asio32.dll` (x86), and `asio_host_test64/32.exe`.
2. Run `python tools/check_win81_imports.py` on `ds_orca_uac2.sys`.
3. Create/reuse project test certificate `build/cert/ds_orca_test_root.pfx` & `.cer` (`New-SelfSignedCertificate -Type CodeSigningCert -HashAlgorithm SHA256`, CN=`DS-ORCA MK3 Test Root`).
4. Stage files in `dist/ds-orca-mk3-driver/`, run `Inf2Cat.exe /driver:dist\ds-orca-mk3-driver /os:6_3_X64,10_X64` (verify `chkinf` / `InfVerif` if available in WDK), sign `.sys` and `.cat` with `signtool sign /fd SHA256`, and verify with `signtool verify /pa /v` (allowing untrusted test root or verifying against exported `.cer` chain).
Run: `powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1`
Expected: `dist/ds-orca-mk3-driver/` populated with all 8 files, `check_win81_imports.py` PASS, `Inf2Cat` PASS, `signtool` PASS.

- [ ] **Step 3: Commit INF, offline installer scripts, and distribution build pipeline**

```bash
git add pkg/ scripts/build_dist.ps1
git commit -m "build: add INF, offline Win 8.1 installer scripts, and test-signing pipeline"
```

---

### Task 8: Live Verification in VMware Windows 8.1 x64 VM & Airgapped Mac Mini Acceptance

**Files:**
- Create: `tests/vm_verify.ps1`
- Create: `docs/verification-report.md`

**Interfaces:**
- Consumes: `dist/ds-orca-mk3-driver/`, `build/asio_host_test64.exe`, `build/asio_host_test32.exe`.
- Produces: `docs/verification-report.md` containing recorded Driver Verifier logs, multi-client WASAPI+ASIO pass logs (matching & mismatched rates), crash/hot-unplug stress results, and Pro Tools 12.5 Mac mini acceptance results.

- [ ] **Step 1: Write `tests/vm_verify.ps1` covering all automated VM stress tests**

Script runs inside the elevated Windows 8.1 x64 VM (Test-Signing enabled, Driver Verifier active on `ds_orca_uac2.sys` with Special Pool, Pool Tracking, I/O Verification, Force IRQL Checking):
1. Runs `dist\ds-orca-mk3-driver\install.bat` offline; verifies `DS-ORCA MK3` binds on `MI_00` and `MI_03` stays on `HidUsb`.
2. Verifies Windows audio endpoints `Speakers (DS-ORCA MK3)` and `Line (DS-ORCA MK3)` appear active.
3. Launches continuous WASAPI Shared Mode sine/wave render playback at **48 kHz** AND simultaneously runs `asio_host_test64.exe --live` at **44.1 kHz, 48 kHz, and 96 kHz** (and `asio_host_test32.exe --live` for WOW64 coverage—Review Focus #4), asserting zero exclusive lock and continuous callbacks.
4. **Crash recovery test (Review Focus #1):** Starts `asio_host_test64.exe --live --hold 10000`, forcefully kills it with `Stop-Process -Force` (`TerminateProcess`) while streaming alongside WASAPI playback, verifies WASAPI continues cleanly, and immediately re-runs `asio_host_test64.exe --live` expecting clean reconnect and zero BSOD.
5. **Interactive prompts inside script:** Prompts user/tester for physical USB disconnect/reconnect mid-stream (Review Focus #2) and VM sleep/resume test, then runs `uninstall.bat` and checks `verifier /query` / System Event Log for zero bugchecks or driver errors.

- [ ] **Step 2: Execute `tests/vm_verify.ps1` inside the VMware Windows 8.1 x64 VM with DS-ORCA MK3 attached via USB passthrough**

Run inside VM: `powershell -ExecutionPolicy Bypass -File tests\vm_verify.ps1`
Expected: Every automated and interactive check passes with zero BSODs under Driver Verifier; fix any kernel/ASIO defects uncovered in Tasks 3–7 and re-run `scripts\build_dist.ps1` + `tests\vm_verify.ps1` until clean.

- [ ] **Step 3: Deploy offline bundle to the airgapped Windows 8.1 Mac mini and verify Pro Tools 12.5**

Copy `dist/ds-orca-mk3-driver/` via USB drive to the Mac mini:
1. Run `install.bat` as Administrator (completely offline).
2. Open **Pro Tools 12.5 (64-bit)** -> Setup -> Playback Engine -> select **DS-ORCA MK3**; open Hardware Setup / ASIO Control Panel and verify buffer sizes `64, 128, 256, 512`.
3. Record and play back 2-in/2-out audio at `44.1 kHz`, `48 kHz`, and `96 kHz`.
4. With Pro Tools 12.5 open (idle and playing), launch external media player / browser / sample browser and verify simultaneous playback through DS-ORCA MK3 outputs with zero dropouts or ASIO4ALL/Voicemeeter workarounds.
5. Unplug and replug the DS-ORCA MK3 and reboot to verify persistence.

- [ ] **Step 4: Record final test evidence in `docs/verification-report.md` and commit**

```bash
git add tests/vm_verify.ps1 docs/verification-report.md
git commit -m "docs: record Windows 8.1 VM and Pro Tools 12.5 verification results"
```

---

## Self-Review Results

- **Spec coverage:** All spec sections map directly to tasks — Pre-kernel hardware recon (§6 -> Task 1), UAC2 descriptors & dual clocks (§2 -> Tasks 2 & 3), pure WDM/PortCls WaveRT + Topology + multi-client mismatched-rate kernel resampler (§7.1 -> Tasks 2, 3, 4), private IOCTL + MDL/`KEVENT` bridge (§7.1 -> Task 5), dual-arch ASIO 2.3 COM DLLs + minimal Win32 control panel (§7.2 -> Task 6), SHA-256 test-signing + Win 8.1 ABI check + airgapped offline bundle (§8 -> Task 7), VMware Win 8.1 VM Driver Verifier + Mac mini Pro Tools 12.5 verification (§9 -> Task 8).
- **Step granularity & clarity:** Every task carries concrete file paths, exact `Interfaces:` signatures (`Consumes`/`Produces`), failing-test-first TDD verification steps, and exact commands without bloating into full source transcripts.
- **Type & name consistency:** Checked `DSORCA_*` struct names, `GUID_DEVINTERFACE_DSORCA_ASIO`, `DsOrcaUsb*`, `DsOrcaAsio*`, `dsorca_*`, and output artifact filenames (`ds_orca_uac2.sys`, `ds_orca_asio64.dll`, `ds_orca_asio32.dll`, `ds_orca_test_root.cer`) across all 8 tasks—all match identically.
- **Review Focus coverage:** All 5 failure modes (`TerminateProcess` cleanup, USB surprise removal, dual-clock capture skew, WOW64 + Pro Tools 12.5 call sequence, Win 8.1 ABI + `pnputil` compatibility) are explicitly pinned to tests in Tasks 2, 3, 5, 6, 7, and 8.
