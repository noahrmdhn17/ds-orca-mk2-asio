# AI Agent Hardware Porting Prompt

Use the prompt below with any AI coding agent (Claude Code, Codex, Cursor, Windsurf, Antigravity, Gemini CLI, etc.) to port `ds-orca-mk3-driver` to another compatible USB Audio interface.

The prompt enforces a **live hardware compatibility gate** before any code is modified:

- **Hard stop** if your interface is **UAC 1.0**, **non-High-Speed USB** (e.g., Full-Speed), or uses **Asynchronous Isochronous OUT with an explicit feedback endpoint**.
- **Guided port** if your interface is **USB 2.0 High-Speed, UAC 2.0, Synchronous Isochronous OUT** — including multi-channel devices (`> 2` inputs or `> 2` outputs).

## Prerequisites

1. **Target USB audio interface physically plugged in** to your PC (do not run this workflow offline without the hardware attached).
2. **Hardware Profiling Tool:**
   - **Recommended for full reverse engineering & cross-platform UAC 1.0/2.0/3.0 profiling:** [**`momochisoundpost/usb-audio-probe`**](https://github.com/momochisoundpost/usb-audio-probe) — dedicated zero-dependency Python 3.10+ profiler spun off from `tools/uac2_probe.py` (decodes UAC 1/2/3 descriptors, sync models, chipset quirks, read-only EP0 entity states, DSD/HID/DFU, and emits AI-ready Markdown + JSON dossiers on Linux and Windows).
   - **Quick in-repo Windows gate:** `tools/uac2_probe.py` (Python 3) remains bundled in this repository for direct Windows `--check-compat` gating alongside `tools/check_win81_imports.py`.
3. **Local WDK + MSVC toolchain** (`10.0.26100.0` kits + `10.0.22621.0` `km\x86` + MSVC) configured at `.tools\toolchain`, `..\..\.tools\toolchain`, or `%DSORCA_TOOLCHAIN%` (see `AGENTS.md`).
4. **Windows Test-Signing** enabled on the 64-bit test PC or VM (`bcdedit /set testsigning on` + reboot) before running the final human hardware/DAW verification checklist.

## How to Use

1. Clone this repository and open a terminal or IDE workspace at the repository root.
2. Plug in your target USB audio interface and verify Windows detects it.
3. Copy the entire prompt inside the fenced block below and paste it into your AI coding agent.

---

## Copy-Pasteable Porting Prompt

````markdown
You are porting the `ds-orca-mk3-driver` Windows WDM/WaveRT + ASIO 2.3 + tray control panel stack to my own USB audio interface.

## Mandatory Rules

1. **Read `AGENTS.md` first** and obey every architecture and ABI invariant:
   - Pure WDM + PortCls WaveRT targeting Windows Vista SP2+ x64 & x86 (`NTDDI_VISTA`, `/SUBSYSTEM:NATIVE,6.00`, `POOL_NX_OPTIN=1` with `NonPagedPool`/`ExDefaultMdlProtection`, `BufferOverflowK.lib`) with **zero KMDF (`Wdf*`)**, **no Windows 7+/8+/10+ kernel imports** (such as `PcUnregisterAdapterPowerManagement`), **no `IoIs32bitProcess` on x86**, and **no static `ChangeWindowMessageFilterEx` in user-mode** (`tools/check_win81_imports.py` must pass at `<= 6.0` on both x64 and x86 `.sys` and `--usermode` PEs).
   - Pure C11 integer-only `core/` (`/TC /std:c11`, no floating point in kernel, no Windows headers).
   - WOW64-safe kernel/user ABI in `shared/dsorca_ioctl.h` with compile-time `sizeof` assertions (`dsorca_chk_*_size`).
   - Non-exclusive `\ctrl` interface (`GUID_DEVINTERFACE_DSORCA_CONTROL`) vs. exclusive single-DAW `\asio` interface (`GUID_DEVINTERFACE_DSORCA_ASIO`).
   - Full PnP removal, vetoed removal, sleep/resume, and surprise-removal safety in `driver/adapter.cpp` and `panel/ds_orca_panel.cpp`.
2. **Require live plugged-in hardware:** Before inspecting or editing any code, confirm with me that my target USB audio interface is physically plugged in (or that I have provided a live dossier captured by [`momochisoundpost/usb-audio-probe`](https://github.com/momochisoundpost/usb-audio-probe) from the plugged-in hardware).
3. **Never guess hardware parameters:** Never invent or assume VID, PID, `bcdDevice`, endpoints, `wMaxPacketSize`, `bSubslotSize`, channel counts, or UAC 2.0 entity IDs. Every hardware fact must come directly from [`usb-audio-probe`](https://github.com/momochisoundpost/usb-audio-probe) or `tools/uac2_probe.py` against the live plugged-in device.

---

## Phase 1 — Live Hardware Recon & Compatibility Gate

1. Run:
   ```powershell
   python tools/uac2_probe.py --list
   ```
2. Show me the detected USB Audio devices and ask me to confirm which entry (`VID:PID`) is my target interface.
   - If my target interface does not appear, **STOP** and ask me to plug it in and verify it is visible in Windows Device Manager before continuing.
3. Once I confirm the target `VID` and `PID`, run the compatibility gate (replace `<VID>` and `<PID>`, e.g., `0x0D8C` and `0x0270`):
   ```powershell
   python tools/uac2_probe.py --vid <VID> --pid <PID> --check-compat
   ```
4. **Hard-Stop Compatibility Gate:**
   Check the `verdict` printed by `--check-compat`:
   - If `verdict` is `incompatible` — specifically any of:
     - **UAC 1.0** (`bcdADC < 0x0200`, e.g., `0x0100`, or non-UAC2 audio descriptors),
     - **Non-High-Speed USB** (`speed != HighSpeed`, e.g., `FullSpeed` or `LowSpeed`),
     - **Asynchronous Isoch OUT** (`OUT_sync != Synchronous`) **and/or an explicit feedback IN endpoint** (`feedback=True`, `bmAttributes & 0x30 == 0x10` on the playback interface), or
     - Missing playback isochronous OUT or capture isochronous IN endpoint —
     **STOP IMMEDIATELY.**
     - Do **not** edit any source, INF, or build files.
     - Output a clear **Incompatibility Report** containing the exact probed device summary (`VID`/`PID`, product string, `speed`, `bcdADC`, `PB`/`CAP` channel counts, `OUT_sync`, `feedback`), the exact rejection `reasons` from `tools/uac2_probe.py --check-compat`, and a concise explanation of why this architecture does not fit (specifically: `core/cadence.c` drives High-Speed 125 us Synchronous Isoch OUT via microframe cadence without a feedback-endpoint rate-control loop, and `core/uac2_desc.c` / `driver/usb_uac2.c` require UAC 2.0 `ac_bcd_adc == 0x0200` and High-Speed isochronous pipes).
5. **Proceed Gate:**
   - Only proceed if `verdict` is `compatible_same` or `compatible_extra_channels` (High-Speed USB 2.0, UAC 2.0 `bcdADC=0x0200`, Synchronous Isoch OUT with `feedback=False`, and capture Isoch IN present).
   - Once `--check-compat` passes, capture the live recon report (replace `<VID>`, `<PID>`, and `<model>`):
     ```powershell
     python tools/uac2_probe.py --vid <VID> --pid <PID> --report docs/recon-<model>.md
     ```
     Then proceed to Phase 2.

---

## Phase 2 — Standalone Port vs. Upstream Contribution Plan

Ask me for:
1. A short lowercase product/brand slug (e.g., `myiface`) and human-readable device name.
2. If `verdict == compatible_same`: whether I want a **standalone isolated driver** or intend to **contribute hardware support back** to `ds-orca-mk3-driver` after verifying locally.

Then follow the matching path below and inspect `docs/recon-<model>.md` before editing any code.

### Path A — `compatible_same` (2-in / 2-out, same behavior as DS-ORCA MK3)

- **Build & verify locally first.** Check `docs/recon-<model>.md` against `core/uac2_desc.c` and `driver/topology.cpp` to confirm whether alt settings, `bSubslotSize`/`bBitResolution`, `wMaxPacketSize`, Clock Source IDs, and Feature Unit channel controls (`bmaControls`) match `DSORCA_UAC2_DESC` assumptions.
- **If contributing upstream back to `ds-orca-mk3-driver`:**
  - Once built and human-verified on the physical hardware, I can contribute `docs/recon-<model>.md` and the new hardware ID (`USB\VID_<VID>&PID_<PID>&MI_<IF>`) in `pkg/ds_orca_uac2.inf` (`[DsOrca.NTamd64]` and `[DsOrca.NTx86]`) via a GitHub PR or issue on `ds-orca-mk3-driver`.
- **If building a standalone driver (must coexist safely with DS-ORCA MK3):**
  Never reuse DS-ORCA MK3's identifiers. Generate fresh UUIDs and rename every collision-prone identifier:
  1. `shared/dsorca_ioctl.h`: Generate fresh `GUID_DEVINTERFACE_DSORCA_ASIO` and `GUID_DEVINTERFACE_DSORCA_CONTROL` GUIDs, and bump/set `DSORCA_DRIVER_VERSION_PACKED` (update matching GUID/version assertions in `tests/test_core.c`).
  2. `shared/dsorca_panel_ipc.h`, `panel/ds_orca_panel.cpp`, `panel/volume_endpoint.cpp`, `panel/panel_backend.cpp`, & `panel/panel_ui.cpp`: Rename `DSORCA_PANEL_WND_CLASS`, `DSORCA_PANEL_REG_PATH`, `DSORCA_ASIO_REG_PATH`, `DSORCA_CONFIG_CHANGED_EVENT`, `DSORCA_WM_SHOW_PANEL_MSG`, `kSingleInstanceMutex`, `kExitPanelMsgName`, the `L"DS-ORCA MK3"` endpoint friendly-name match in `panel/volume_endpoint.cpp`, the tray/status strings in `panel/panel_backend.cpp`, and the title/about/version/fallback strings in `panel/panel_ui.cpp`.
  3. `asio/ds_orca_asio.cpp` (plus `asio/control_panel.cpp`, `asio/control_panel.rc`, and `tests/asio_host_test.cpp`): Generate a fresh ASIO COM CLSID (`CLSID_DsOrcaAsio`, `kClsidString`, `kClsidRegKey`, `kInprocRegKey`), and rename `kAsioRegKey`, `kDriverName`, `DllRegisterServer` `L"DS-ORCA MK3"` description strings, and channel label strings in `getChannelInfo`.
  4. `pkg/ds_orca_uac2.inf`, `pkg/install.bat`, `pkg/uninstall.bat`: Update the hardware ID (`USB\VID_<VID>&PID_<PID>&MI_<IF>`), service name (`AddService`), `ServiceBinary`, `CatalogFile`, `[SourceDisksFiles]`, `[Strings]`, `DriverVer`, binary/cert/INF filenames, and panel install/registry/autostart paths (`DS-ORCA MK3`, `HKLM\Software\DS-ORCA-MK3`, and `HKLM\Software\Microsoft\Windows\CurrentVersion\Run` `"DS-ORCA MK3 Control Panel"` autostart value).
  5. `driver/build_driver.cmd`, `driver/ds_orca_uac2.vcxproj`, `asio/build_asio.cmd`, `asio/ds_orca_asio.vcxproj`, `panel/build_panel.cmd`, and `scripts/build_dist.ps1`: Rename output binaries (`.sys`, `64.dll`, `32.dll`, `.exe`, `.cat`), `dist\<slug>-driver\`, and test-signing cert subject/filenames (`$TestCertSubject`, `build\cert\...`).

### Path B — `compatible_extra_channels` (>2 in or >2 out, Sync-OUT UAC 2.0)

- **Standalone isolation is mandatory.** Apply all fresh GUID/CLSID, IPC, INF, service, binary, certificate, and installer renames from Path A so this driver never collides with DS-ORCA MK3.
- Adapt the stack using this exact file-by-file checklist:
  1. **`shared/dsorca_ioctl.h`:**
     - Update `DSORCA_NUM_IN_CHANNELS`, `DSORCA_NUM_OUT_CHANNELS`, and `DSORCA_TOTAL_PLANES` (`(DSORCA_NUM_IN_CHANNELS + DSORCA_NUM_OUT_CHANNELS) * DSORCA_NUM_HALF_BUFFERS`).
     - Update `DSORCA_PLANE_IN(ch, half)` and `DSORCA_PLANE_OUT(ch, half)` so output planes start after all input planes (`(DSORCA_NUM_IN_CHANNELS * DSORCA_NUM_HALF_BUFFERS) + ((ch) * DSORCA_NUM_HALF_BUFFERS) + (half)`).
     - Preserve WOW64 layout/alignment and update compile-time `sizeof` assertions (`dsorca_chk_*_size`) if any struct changes.
  2. **`core/uac2_desc.h` & `core/uac2_desc.c`:**
     - Extend `DSORCA_UAC2_DESC` and `dsorca_parse_uac2_config` to record channel counts (`bNrChannels` from `AS_GENERAL`), `wMaxPacketSize` (`pb_mps16`/`pb_mps24`, `cap_mps16`/`cap_mps24`), alt settings (`pb_alt16`/`pb_alt24`, `cap_alt16`/`cap_alt24`), format subslot/bit-resolution (update if the probed device uses 4-byte subslots rather than 3-byte packed 24-bit), and Feature Unit / Clock Source topology (`resolve_uac2_topology`).
  3. **`core/pcm24.c` (`.h`), `core/mixer_src.c` (`.h`), `core/cadence.c` (`.h`):**
     - `core/pcm24.c`: Generalize `dsorca_pack_interleaved_s32_to_s24` and `dsorca_unpack_interleaved_s24_to_s32` (or add `N`-channel / 32-bit-subslot helpers) for the probed channel counts and wire subslot size.
     - `core/cadence.c`: Keep `dsorca_cadence_init` and `dsorca_cadence_next_uframe_frames` frame-based (microframe cadence yields audio *frames* per 125 us microframe, independent of channel count).
     - `core/mixer_src.c`: Keep `DSORCA_SRC_STATE` and `DSORCA_DRIFT_FIFO` (`dsorca_src_process_interleaved_s32`, `dsorca_mix_render_planes`, `dsorca_fifo_init`, `dsorca_fifo_push`, `dsorca_fifo_pop_resampled`) pure C11 integer-only, and adapt mixing/FIFO storage for `N`-channel ASIO + stereo WDM routing (e.g., mixing stereo WDM render onto output channels 1–2 while passing channels `3..N` through, and capturing stereo WDM from channels 1–2).
  4. **`driver/driver.h`, `driver/usb_uac2.c`, `driver/usb_isoch.c`, `driver/asio_iface.cpp`, `driver/wavert.cpp`, `driver/topology.cpp`:**
     - `driver/driver.h`: Update `DSORCA_MAX_UFRAME_BYTES` (sized from `max(pb_mps24, cap_mps24)` in the recon report instead of `156u`), `DSORCA_MAX_FRAMES_PER_UFRAME`, `DSORCA_ISOCH_URB_CTX::ScratchFrames`, `DSORCA_ASIO_SLOT::InCh`/`OutCh`, `DSORCA_ENGINE_MIXER` scratch buffers (`RenderWdmInScratch`, `RenderWdmOutScratch`, `CaptureInScratch`, `CaptureWdmOutScratch`, `AsioPopScratch`), and `DSORCA_TOPOLOGY_STATE`.
     - `driver/usb_uac2.c`: Verify `DsOrcaUsbInit` packet-size checks against the updated `DSORCA_MAX_UFRAME_BYTES`, plus `DsOrcaUsbQueryClockRanges` and `DsOrcaUsbEnsureStreamingLocked`.
     - `driver/usb_isoch.c`: Replace the hardcoded `6u` bytes-per-frame and `2u` channel stride in `DsOrcaIsochFillOutUrb`, `DsOrcaIsochProcessCompletedOutUrb`, and `DsOrcaIsochProcessCompletedInUrb` with the actual `channels * subslot_bytes` frame size and channel stride.
     - `driver/asio_iface.cpp`: Verify `DsOrcaAsioIoctlGetCaps`, `DsOrcaAsioIoctlPrepareBuffers` (`DSORCA_NUM_IN_CHANNELS`, `DSORCA_NUM_OUT_CHANNELS`, `DSORCA_TOTAL_PLANES`, `DSORCA_PLANE_IN`, `DSORCA_PLANE_OUT`), and latency estimates (`DsOrcaAsioCalcOutputLatencySamples`, `DsOrcaAsioCalcInputLatencySamples`).
     - `driver/wavert.cpp`: Update `DsOrcaMixerInit`, `DsOrcaMixerPullRenderFrames`, and `DsOrcaMixerPushCaptureFrames` for `N`-channel `InCh`/`OutCh` planes and `CaptureFifoStorage` sizing, and update `g_DsOrcaWavePinDataRanges` / `DsOrcaParseWaveFormat` if changing WDM channel count.
     - `driver/topology.cpp`: Match `CDsOrcaTopologyMiniport::QueryInitialFeatureUnitRanges`, `PropertyHandler_Volume`, and `PropertyHandler_Mute` to the probed Feature Unit IDs and `bmaControls` (master vs. per-channel controls).
  5. **`asio/ds_orca_asio.cpp` & `panel/`:**
     - `asio/ds_orca_asio.cpp`: Verify `CDsOrcaAsio::getChannels`, `CDsOrcaAsio::getChannelInfo` (channel names), and `CDsOrcaAsio::createBuffers` (`seenIn[DSORCA_NUM_IN_CHANNELS]`, `seenOut[DSORCA_NUM_OUT_CHANNELS]`, `DSORCA_PLANE_IN`/`DSORCA_PLANE_OUT` mapping, `m_inChannelActive`, `m_outChannelActive`).
     - `panel/`: Update `panel/panel_backend.cpp`, `panel/panel_ui.cpp`, and `panel/volume_endpoint.cpp` for any renamed branding or expanded channel volume/status display.
  6. **`tests/test_core.c` & `tests/asio_host_test.cpp`:**
     - Update `test_ioctl_abi_sizes` (plane indices and struct sizes), descriptor/PCM/mixer unit tests in `tests/test_core.c`, and multi-channel `getChannels`/`getChannelInfo`/`createBuffers` + CLSID checks in `tests/asio_host_test.cpp`.

---

## Phase 3 — Build, Automated Audits & Mandatory Human-in-the-Loop Testing

1. Run the full offline build, test, Vista (`6.0`) PE import audit, and dual-signing pipeline:
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1
   ```
   Confirm all x64 & x86 builds, `test_core64/32.exe`, `asio_host_test64/32.exe --unit`, `wasapi_player64/32.exe --self-test`, `x64`/`Win32` `ds_orca_panel.exe --self-test`, `tools/check_win81_imports.py` (kernel & `--usermode`), `InfVerif`, `Inf2Cat`, offline dual-signing verification, and the 12-file `dist\` bundle succeed with zero errors.
2. **Stop and hand off to me for mandatory physical hardware & DAW testing.** Do **not** claim the port is verified on live audio from automated unit tests alone. Present this exact test checklist for me to run and report back:
   - [ ] **Enable Test-Signing** on the Windows test machine/VM (`bcdedit /set testsigning on` as Administrator, then reboot).
   - [ ] **Install the driver bundle** by running `install.bat` as Administrator from the generated `dist\` folder.
   - [ ] **Verify Device Manager & Panel:** Confirm the interface appears under **Sound, video and game controllers** (`MEDIA` class) with no yellow warning icon (`!`), and the tray control panel shows `Connected (USB High-Speed)` with the right VID/PID and sample rate.
   - [ ] **Test Windows Audio (WASAPI / WDM):** Play audio from Windows/browser across supported sample rates (`44.1`–`192 kHz`) and check volume/mute controls.
   - [ ] **Test DAW ASIO I/O across ALL channels:** Open a DAW (e.g., REAPER, FL Studio, Ableton Live, Nuendo, or Pro Tools), select the ASIO driver, and test playback + recording on every input and output channel (check for silence, channel swaps, distortion, clicks/pops, or drift).
   - [ ] **Test multi-client mismatched rates:** Play browser/WASAPI audio simultaneously with an active DAW ASIO session at both matching and mismatched sample rates (e.g., `48 kHz` WASAPI + `44.1 kHz` / `96 kHz` ASIO).
   - [ ] **Test sample-rate switches, buffer sizes, and Safe Mode:** Switch rates, test buffer sizes (`64`–`2048` samples), and toggle Safe Mode.
   - [ ] **Test hot-unplug / surprise removal & replug:** Unplug and replug the USB interface while both the DAW and control panel are open (verify clean disconnect/reconnect and no BSOD).
   - [ ] **Report back:** Share any audio glitches, channel-routing issues, crashes/BSODs, or edge cases so we can iterate before finalizing.
````
